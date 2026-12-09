#include<VM/disks.h>

#include<stdio.h>
#include<stdint.h>
#include<stdlib.h>
#include<pthread.h>
#include<stdatomic.h>

#include<VM/vm_interrupts.h>
#include<VM/vm.h>

static int dc_wait_ack(disk_controller* dc) {
    while (atomic_load(&dc->interrupt_register) != 0) {
        if (atomic_load(&dc->stop_requested)) return -1;
    }
    return atomic_load(&dc->stop_requested) ? -1 : 0;
}

static void* dc_work_loop(void* arg) {
    disk_controller* dc = (disk_controller*) arg;

    while (!atomic_load(&dc->stop_requested)) {
        uint32_t command;
        do {
            if (atomic_load(&dc->stop_requested)) return NULL;
            command = atomic_load(&dc->operation_register);
        } while ((command & 0xFF) == 0);
        uint8_t oper = (uint8_t)command;
        uint16_t sector_count = (uint16_t)(command >> 16);
        atomic_store(&dc->status_register, DC_STATUS_BUSY);
        atomic_store(&dc->buffer_index, 0);

        uint8_t completion = DISK_INTERRUPT_OPERATION_COMPLETE;
        
        if (oper == DISK_OPER_READ) {
            for(uint32_t i = 0; i < sector_count; i++) {
                if (atomic_load(&dc->stop_requested)) return NULL;
                int r = disk_read_sector(dc, dc->LBA + i);

                if (r != 0) {
                    completion = DISK_INTERRUPT_OPERATION_FAILED;
                    break;
                }
                while (atomic_load(&dc->buffer_index) < SECTOR_SIZE / DATA_REGISTER_WIDTH) {    
                    dc->data_register = dc->transfer_buffer[atomic_load(&dc->buffer_index)];
                    atomic_fetch_add(&dc->buffer_index, 1);
                    atomic_store(&dc->interrupt_register, DISK_INTERRUPT_DATA_READY);

                    ic_interrupt_enqueue(&vm_ic, DISK_INTERRUPT_VECTOR);

                    if (dc_wait_ack(dc) != 0) return NULL;
                }
                atomic_store(&dc->buffer_index, 0);
            }
        }
        else if (oper == DISK_OPER_WRITE) {
            for(uint32_t i = 0; i < sector_count; i++) {
                if (atomic_load(&dc->stop_requested)) return NULL;

                while (atomic_load(&dc->buffer_index) < SECTOR_SIZE / DATA_REGISTER_WIDTH) {

                    atomic_store(&dc->interrupt_register, DISK_INTERRUPT_WRITE_READY);
                    ic_interrupt_enqueue(&vm_ic, DISK_INTERRUPT_VECTOR);

                    if (dc_wait_ack(dc) != 0) return NULL;

                    dc->transfer_buffer[atomic_load(&dc->buffer_index)] = dc->data_register;
                    atomic_fetch_add(&dc->buffer_index, 1);
                }
                int r = disk_write_sector(dc, dc->LBA + i);
                if (r != 0) {
                    completion = DISK_INTERRUPT_OPERATION_FAILED;
                    break;
                }
                atomic_store(&dc->buffer_index, 0);
            }
        }
        else {
            completion = DISK_INTERRUPT_OPERATION_UNKNOWN;
        }
        if (atomic_load(&dc->stop_requested)) return NULL;
        // Retire the old command before the interrupt handler can submit another.
        atomic_store(&dc->operation_register, 0);
        atomic_store(&dc->status_register, DC_STATUS_IDLE);
        atomic_store(&dc->interrupt_register, completion);
        ic_interrupt_enqueue(&vm_ic, DISK_INTERRUPT_VECTOR);
        if (dc_wait_ack(dc) != 0) return NULL;
    }
    return NULL;
}

dc_thread* dc_init() {
    dc_thread* t = (dc_thread*) malloc(sizeof(dc_thread));
    t->dc = (disk_controller*) calloc(1, sizeof(disk_controller));
    atomic_init(&t->dc->buffer_index, 0);
    atomic_init(&t->dc->operation_register, 0);
    atomic_init(&t->dc->interrupt_register, 0);
    atomic_init(&t->dc->status_register, DC_STATUS_IDLE);
    atomic_init(&t->dc->stop_requested, false);
    disk_init(t->dc);

    t->worker = (pthread_t*) malloc(sizeof(pthread_t));
    pthread_create(t->worker, NULL, dc_work_loop, t->dc);

    return t;
}

void disk_init(disk_controller* dc) {
    char filename[100] = {0};

    for(size_t i = 0; i < sizeof(dc->disks) / sizeof(FILE*); i++) {
        snprintf(filename, sizeof(filename), "disks/disk%zu.img", i);
        FILE* file = fopen(filename, "rb+");
        if (file) {
            dc->disks[i] = file;
            dc->active_disks++;
        }
    }
}

int disk_read_data(disk_controller* dc, uint16_t* result) {
    *result = dc->data_register;
    return 0;
}

int disk_write_data(disk_controller* dc, uint16_t data) {
    dc->data_register = data;
    return 0;
}

int disk_read_interrupt(disk_controller* dc, uint8_t* result) {
    *result = atomic_load(&dc->interrupt_register);
    return 0;
}

int disk_read_status(disk_controller* dc, uint8_t* result) {
    *result = atomic_load(&dc->status_register);
    return 0;
}

int disk_read_active(disk_controller* dc, uint8_t* result) {
    *result = dc->active_disks;
    return 0;
}

int disk_read_lba(disk_controller* dc, uint32_t* result) {
    *result = dc->LBA;
    return 0;
}

int disk_read_operation(disk_controller* dc, uint32_t* result) {
    *result = atomic_load(&dc->operation_register);
    return 0;
}

int disk_write_lba(disk_controller* dc, uint32_t lba) {
    if (atomic_load(&dc->operation_register) != 0) return -1;
    dc->LBA = lba;
    return 0;
}

int disk_write_interrupt(disk_controller* dc, uint8_t code) {
    atomic_store(&dc->interrupt_register, code);
    return 0;
}

int disk_write_operation(disk_controller* dc, uint32_t oper) {
    uint32_t idle = 0;
    return atomic_compare_exchange_strong(&dc->operation_register, &idle, oper) ? 0 : -1;
}

int disk_read_sector(disk_controller* dc, uint32_t LBA) {
    uint8_t disk_id = (uint8_t)(atomic_load(&dc->operation_register) >> 8);
    FILE* f = dc->disks[disk_id];

    if (!f) return -1; // UNKNOWN DISK

    int s = fseek64(f, (file_offset_t) LBA * SECTOR_SIZE, SEEK_SET);
    if (s != 0) return -2; // OUT OF RANGE OFFSET

    uint64_t r = fread(dc->transfer_buffer, sizeof(uint8_t), SECTOR_SIZE, f);

    if (r == 0) return -3; // READ FAILURE
    else if (r != SECTOR_SIZE) return -4; // PARTIAL READ

    return 0;
}

int disk_write_sector(disk_controller* dc, uint32_t LBA) {
    uint8_t disk_id = (uint8_t)(atomic_load(&dc->operation_register) >> 8);
    FILE* f = dc->disks[disk_id];

    if (!f) return -1; // UNKNOWN DISK

    int s = fseek64(f, (file_offset_t) LBA * SECTOR_SIZE, SEEK_SET);
    if (s != 0) return -2; // OUT OF RANGE OFFSET

    uint64_t r = fwrite(dc->transfer_buffer, sizeof(uint8_t), SECTOR_SIZE, f);

    if (r == 0) return -3; // WRITE FAILURE
    else if (r != SECTOR_SIZE) return -4; // PARTIAL WRITE

    return 0;
}

void dc_destroy(dc_thread* t) {
    if (t == NULL) return;
    atomic_store(&t->dc->stop_requested, true);
    pthread_join(*t->worker, NULL);
    for (size_t i = 0; i < sizeof(t->dc->disks) / sizeof(t->dc->disks[0]); ++i) {
        if (t->dc->disks[i] != NULL) fclose(t->dc->disks[i]);
    }
    free(t->worker);
    free(t->dc);
    free(t);
}
