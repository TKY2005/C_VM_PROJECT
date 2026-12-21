#include<stdint.h>

#include<VM/vm_io.h>
#include<VM/vm.h>
#include<VM/vm_interrupts.h>
#include<VM/vm_display.h>
#include<VM/disks.h>
#include<Memory/memory.h>
#include<Timing/clock.h>

int io_read(uint8_t port, uint32_t* result) {
    uint8_t disk_byte;
    uint16_t disk_word;
    int status;

    switch(port) {
        case DISK_INTERRUPT_PORT:
            if (vm_dc == NULL) return -1;
            status = disk_read_interrupt(vm_dc->dc, &disk_byte);
            if (status == 0) *result = disk_byte;
            return status;
        case DISK_DATA_PORT:
            if (vm_dc == NULL) return -1;
            status = disk_read_data(vm_dc->dc, &disk_word);
            if (status == 0) *result = disk_word;
            return status;
        case DISK_LBA_PORT:
            if (vm_dc == NULL) return -1;
            return disk_read_lba(vm_dc->dc, result);
        case DISK_OPER_PORT:
            if (vm_dc == NULL) return -1;
            return disk_read_operation(vm_dc->dc, result);
        case DISK_STATUS_PORT:
            if (vm_dc == NULL) return -1;
            status = disk_read_status(vm_dc->dc, &disk_byte);
            if (status == 0) *result = disk_byte;
            return status;
        case DISK_ACTIVE_PORT:
            if (vm_dc == NULL) return -1;
            status = disk_read_active(vm_dc->dc, &disk_byte);
            if (status == 0) *result = disk_byte;
            return status;
        case IC_DATA_PORT:
            return ic_read_data(&vm_ic, (uint8_t*) result);
        
        case DISP_WIDTH_PORT:
            return disp_getw(display, (uint16_t*) result);

        case DISP_HEIGHT_PORT:
            return disp_geth(display, (uint16_t*) result);

        case TIMER_INTERVAL_PORT:
            return clock_getinterval(result);

        case KEYBOARD_DATA_PORT:
            return keyboard_getkey(display->kb, (uint8_t*) result);

        case MEM_SIZE_PORT:
            return mem_get_size(&vm_memory, result);
        default:
            return -1;
    }
}

int io_write(uint8_t port, uint32_t data) {
    switch(port) {
        case DISK_INTERRUPT_PORT:
            if (vm_dc == NULL) return -1;
            return disk_write_interrupt(vm_dc->dc, (uint8_t)data);
        case DISK_DATA_PORT:
            if (vm_dc == NULL) return -1;
            return disk_write_data(vm_dc->dc, (uint16_t)data);
        case DISK_LBA_PORT:
            if (vm_dc == NULL) return -1;
            return disk_write_lba(vm_dc->dc, data);
        case DISK_OPER_PORT:
            if (vm_dc == NULL) return -1;
            return disk_write_operation(vm_dc->dc, data);
        case IC_COMMAND_PORT:
            return ic_run_command(&vm_ic, (uint8_t) data);
        case IC_DATA_PORT:
            return ic_write_data(&vm_ic, (uint8_t) data);
        
        case KEYBOARD_CMD_PORT:
            return keyboard_run_command(display->kb);
        case DISP_CMD_PORT:
            return disp_clear_scr(&display_arguments);
        default:
            return -1;
    }
}
