#ifndef DISKS_H
#define DISKS_H

#define _FILE_OFFSET_BITS 64

#include<stdio.h>
#include<stdint.h>
#include<pthread.h>
#include<stdatomic.h>
#include<stdbool.h>

#include <stdio.h>
#include <stdint.h>

#if defined( PLT_WIN )
    #define fseek64 _fseeki64
    #define ftell64 _ftelli64
    typedef int64_t file_offset_t;
#else
    #include <sys/types.h>
    #define fseek64 fseeko
    #define ftell64 ftello
    typedef off_t file_offset_t;
#endif

#define DISK_INTERRUPT_VECTOR 0x0A

#define SECTOR_SIZE 512
#define DATA_REGISTER_WIDTH 2


#define DC_STATUS_IDLE                      0x01
#define DC_STATUS_BUSY                      0x02
#define DC_STATUS_INACTIVE                  0x03

#define DISK_INTERRUPT_DATA_READY           0x01
#define DISK_INTERRUPT_WRITE_READY          0x02
#define DISK_INTERRUPT_OPERATION_COMPLETE   0x03
#define DISK_INTERRUPT_OPERATION_FAILED     0x04
#define DISK_INTERRUPT_OPERATION_UNKNOWN    0x05
#define DISK_INTERRUPT_READ_PARTIAL         0x06
#define DISK_INTERRUPT_WRITE_PARTIAL        0x07

#define DISK_INTERRUPT_PORT                 0x30
#define DISK_DATA_PORT                      0x31
#define DISK_LBA_PORT                       0x32
#define DISK_OPER_PORT                      0x33
#define DISK_STATUS_PORT                    0x34
#define DISK_ACTIVE_PORT                    0x35

#define DISK_OPER_READ                      0x01
#define DISK_OPER_WRITE                     0x02

typedef struct disk_controller {
    FILE* disks[256];

    uint16_t transfer_buffer[SECTOR_SIZE / DATA_REGISTER_WIDTH];
    _Atomic uint16_t buffer_index;

    uint16_t data_register;

    uint32_t LBA;
    // Packed command: sector_count[31:16], disk_id[15:8], operation[7:0].
    // The worker decodes an atomic snapshot rather than reading union aliases.
    union {
        _Atomic uint32_t operation_register;
        struct {
            uint8_t operation;
            uint8_t disk_id;
            uint16_t sector_count;
        };
    };

    _Atomic uint8_t interrupt_register;
    _Atomic uint8_t status_register;
    uint8_t active_disks;
    atomic_bool stop_requested;

} disk_controller;

typedef struct dc_thread {
    pthread_t* worker;
    disk_controller* dc;
} dc_thread;

dc_thread* dc_init();
void disk_init(disk_controller* dc);
void dc_destroy(dc_thread* dc);

int disk_write_lba(disk_controller* dc, uint32_t lba);
int disk_write_data(disk_controller* dc, uint16_t data);
int disk_write_interrupt(disk_controller* dc, uint8_t code);
int disk_write_operation(disk_controller* dc, uint32_t oper);

int disk_read_lba(disk_controller* dc, uint32_t* result);
int disk_read_operation(disk_controller* dc, uint32_t* result);

int disk_read_interrupt(disk_controller* dc, uint8_t* result);
int disk_read_status(disk_controller* dc, uint8_t* result);
int disk_read_active(disk_controller* dc, uint8_t* result);
int disk_read_data(disk_controller* dc, uint16_t* result);


int disk_read_sector(disk_controller* dc, uint32_t LBA);
int disk_write_sector(disk_controller* dc, uint32_t LBA);

#endif
