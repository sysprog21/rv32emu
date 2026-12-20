/*
 * rv32emu is freely redistributable under the MIT License. See the file
 * "LICENSE" for information on usage and redistribution of this file.
 */

#pragma once

#include "feature.h"

#if RV32_HAS(VIRTIO_NET)
#include "netdev.h"
#endif

#define VIRTIO_VENDOR_ID 0x12345678
#define VIRTIO_MAGIC_NUMBER 0x74726976
#define VIRTIO_VERSION 2
#define VIRTIO_CONFIG_GENERATE 0

#define VIRTIO_STATUS_DRIVER_OK 4
#define VIRTIO_STATUS_FEATURES_OK 8
#define VIRTIO_STATUS_DEVICE_NEEDS_RESET 64

#define VIRTIO_INT_USED_RING 1
#define VIRTIO_INT_CONF_CHANGE 2

#define VIRTIO_DESC_F_NEXT 1
#define VIRTIO_DESC_F_WRITE 2

#define VIRTIO_BLK_DEV_ID 2
#define VIRTIO_BLK_T_IN 0
#define VIRTIO_BLK_T_OUT 1
#define VIRTIO_BLK_T_FLUSH 4
#define VIRTIO_BLK_T_GET_ID 8
#define VIRTIO_BLK_T_GET_LIFETIME 10
#define VIRTIO_BLK_T_DISCARD 11
#define VIRTIO_BLK_T_WRITE_ZEROES 13
#define VIRTIO_BLK_T_SECURE_ERASE 14

#define VIRTIO_BLK_S_OK 0
#define VIRTIO_BLK_S_IOERR 1
#define VIRTIO_BLK_S_UNSUPP 2

/* TODO: support more features */
#define VIRTIO_BLK_F_RO (1 << 5)

#define VIRTIO_RNG_DEV_ID 4

#if RV32_HAS(VIRTIO_SND)
#define VIRTIO_SND_DEV_ID 25
#define IRQ_VSND_BIT(irq) (1U << (irq))
#endif

#if RV32_HAS(VIRTIO_NET)
#define VIRTIO_NET_DEV_ID 1

#define VIRTIO_NET_F_MTU (1U << 3)
#define VIRTIO_NET_F_MAC (1U << 5)
#define VIRTIO_NET_F_STATUS (1U << 16)

#define IRQ_VNET_BIT(base) (1U << (base))
#endif

/* VirtIO MMIO registers */
#define VIRTIO_REG_LIST                  \
    _(MagicValue, 0x000)        /* R */  \
    _(Version, 0x004)           /* R */  \
    _(DeviceID, 0x008)          /* R */  \
    _(VendorID, 0x00c)          /* R */  \
    _(DeviceFeatures, 0x010)    /* R */  \
    _(DeviceFeaturesSel, 0x014) /* W */  \
    _(DriverFeatures, 0x020)    /* W */  \
    _(DriverFeaturesSel, 0x024) /* W */  \
    _(QueueSel, 0x030)          /* W */  \
    _(QueueNumMax, 0x034)       /* R */  \
    _(QueueNum, 0x038)          /* W */  \
    _(QueueReady, 0x044)        /* RW */ \
    _(QueueNotify, 0x050)       /* W */  \
    _(InterruptStatus, 0x60)    /* R */  \
    _(InterruptACK, 0x064)      /* W */  \
    _(Status, 0x070)            /* RW */ \
    _(QueueDescLow, 0x080)      /* W */  \
    _(QueueDescHigh, 0x084)     /* W */  \
    _(QueueDriverLow, 0x090)    /* W */  \
    _(QueueDriverHigh, 0x094)   /* W */  \
    _(QueueDeviceLow, 0x0a0)    /* W */  \
    _(QueueDeviceHigh, 0x0a4)   /* W */  \
    _(ConfigGeneration, 0x0fc)  /* R */  \
    _(Config, 0x100)            /* RW */

enum {
#define _(reg, addr) VIRTIO_##reg = addr >> 2,
    VIRTIO_REG_LIST
#undef _
};

struct virtq_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
};

#define IRQ_VBLK_BIT(base, i) (1 << (base + i))
#define IRQ_VRNG_BIT(irq) (1 << (irq))

typedef struct {
    uint32_t queue_num;
    uint32_t queue_desc;
    uint32_t queue_avail;
    uint32_t queue_used;
    uint16_t last_avail;
    bool ready;
} virtio_blk_queue_t;

typedef struct {
    /* feature negotiation */
    uint32_t device_features;
    uint32_t device_features_sel;
    uint32_t driver_features;
    uint32_t driver_features_sel;
    /* queue config */
    uint32_t queue_sel;
    virtio_blk_queue_t queues[2];
    /* status */
    uint32_t status;
    uint32_t interrupt_status;
    /* supplied by environment */
    uint32_t *ram;
    uint32_t *disk;
    /* Host-owned geometry. The same values are mirrored into the guest
     * visible config space, which the driver may write, so requests are
     * validated against these and never against the mirror.
     */
    uint64_t disk_size;
    uint64_t capacity;
    int disk_fd;
    /* implementation-specific */
    void *priv;
} virtio_blk_state_t;

uint32_t virtio_blk_read(virtio_blk_state_t *vblk, uint32_t addr);

void virtio_blk_write(virtio_blk_state_t *vblk, uint32_t addr, uint32_t value);

uint32_t *virtio_blk_init(virtio_blk_state_t *vblk,
                          char *disk_file,
                          bool readonly);

virtio_blk_state_t *vblk_new(void);

void vblk_delete(virtio_blk_state_t *vblk);

typedef struct {
    uint32_t queue_num;
    uint32_t queue_desc;
    uint32_t queue_avail;
    uint32_t queue_used;
    uint16_t last_avail;
    bool ready;
} virtio_rng_queue_t;

typedef struct {
    uint32_t device_features;
    uint32_t device_features_sel;
    uint32_t driver_features;
    uint32_t driver_features_sel;

    uint32_t queue_sel;
    virtio_rng_queue_t queues[1];

    uint32_t status;
    uint32_t interrupt_status;

    uint32_t *ram;
    int rng_fd;
} virtio_rng_state_t;

uint32_t virtio_rng_read(virtio_rng_state_t *vrng, uint32_t addr);

void virtio_rng_write(virtio_rng_state_t *vrng, uint32_t addr, uint32_t value);

bool virtio_rng_init(virtio_rng_state_t *vrng);

virtio_rng_state_t *vrng_new(void);

void vrng_delete(virtio_rng_state_t *vrng);

#if RV32_HAS(VIRTIO_SND)
typedef struct {
    uint32_t queue_num;
    uint32_t queue_desc;
    uint32_t queue_avail;
    uint32_t queue_used;
    uint16_t last_avail;
    bool ready;
} virtio_snd_queue_t;

typedef struct {
    uint32_t magic;

    uint32_t device_features;
    uint32_t driver_features;
    uint32_t device_features_sel;
    uint32_t driver_features_sel;

    uint32_t queue_sel;

    uint32_t interrupt_status;
    uint32_t status;

    uint32_t *ram;
    void *priv;

    virtio_snd_queue_t queues[4];
} virtio_snd_state_t;

virtio_snd_state_t *vsnd_new(void);

void vsnd_delete(virtio_snd_state_t *vsnd);

bool virtio_snd_init(virtio_snd_state_t *vsnd);

void virtio_snd_reset(virtio_snd_state_t *vsnd);

uint32_t virtio_snd_read(virtio_snd_state_t *vsnd, uint32_t addr);

void virtio_snd_write(virtio_snd_state_t *vsnd, uint32_t addr, uint32_t value);

/* Return completed buffers to the guest: those due at hart cycle @now_cycle,
 * or all of them for VSND_FLUSH.
 */
#define VSND_FLUSH UINT64_MAX
void virtio_snd_refresh_queue(virtio_snd_state_t *vsnd, uint64_t now_cycle);
#endif /* RV32_HAS(VIRTIO_SND) */

#if RV32_HAS(VIRTIO_NET)
typedef struct {
    uint32_t queue_num;
    uint32_t queue_desc;
    uint32_t queue_avail;
    uint32_t queue_used;
    uint16_t last_avail;
    bool ready;
    bool fd_ready;
} virtio_net_queue_t;

typedef struct {
    /* feature negotiation */
    uint32_t device_features;
    uint32_t device_features_sel;
    uint32_t driver_features;
    uint32_t driver_features_sel;
    uint32_t driver_features_high;

    /* queue config */
    uint32_t queue_sel;
    virtio_net_queue_t queues[2];

    /* status */
    uint32_t status;
    uint32_t interrupt_status;

    /* supplied by environment */
    uint32_t *ram;

    /* host network backend */
    netdev_t peer;

    /* implementation-specific */
    void *priv;
} virtio_net_state_t;

uint32_t virtio_net_read(virtio_net_state_t *vnet, uint32_t addr);

void virtio_net_write(virtio_net_state_t *vnet, uint32_t addr, uint32_t value);

bool virtio_net_init(virtio_net_state_t *vnet, const char *net_type);

virtio_net_state_t *vnet_new(void);

bool vnet_delete(virtio_net_state_t *vnet);

void virtio_net_refresh_queue(virtio_net_state_t *vnet);

void virtio_net_reset(virtio_net_state_t *vnet);
#endif /* RV32_HAS(VIRTIO_NET) */

#if RV32_HAS(JIT)
/* Report a device write to guest RAM at [addr, addr + len): payloads, status
 * bytes and used rings alike; see mmu_note_guest_write().
 */
void virtio_guest_written(uint32_t addr, uint32_t len);
#else
static inline void virtio_guest_written(uint32_t addr, uint32_t len)
{
    (void) addr;
    (void) len;
}
#endif

/* Report words written at word index index of guest RAM, as rings use. */
static inline void virtio_used_written(uint32_t index, uint32_t words)
{
    virtio_guest_written(index * 4, words * 4);
}
