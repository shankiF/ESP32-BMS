/**
 * boot_anim — 开机动画帧数据访问
 *
 * 帧数据由 tools/gen_boot_anim.py 生成（RGB565 裸帧序列），
 * 通过 EMBED_FILES 映射到 flash，直接按帧偏移读取，无需拷贝到 RAM。
 */
#include "boot_anim.h"

extern const uint8_t _binary_boot_anim_panda_bin_start[] asm("_binary_boot_anim_panda_bin_start");
extern const uint8_t _binary_boot_anim_moto_bin_start[]  asm("_binary_boot_anim_moto_bin_start");
extern const uint8_t _binary_boot_anim_rabbit_bin_start[] asm("_binary_boot_anim_rabbit_bin_start");
extern const uint8_t _binary_boot_anim_julie_bin_start[]  asm("_binary_boot_anim_julie_bin_start");

const uint16_t *boot_panda_frame(int f)
{
    f %= BOOT_PANDA_FRAMES;
    return (const uint16_t *)(_binary_boot_anim_panda_bin_start +
                              f * BOOT_PANDA_W * BOOT_PANDA_H * 2);
}

const uint16_t *boot_moto_frame(int f)
{
    f %= BOOT_MOTO_FRAMES;
    return (const uint16_t *)(_binary_boot_anim_moto_bin_start +
                              f * BOOT_MOTO_W * BOOT_MOTO_H * 2);
}

const uint16_t *boot_rabbit_frame(int f)
{
    f %= BOOT_RABBIT_FRAMES;
    return (const uint16_t *)(_binary_boot_anim_rabbit_bin_start +
                              f * BOOT_RABBIT_W * BOOT_RABBIT_H * 2);
}

const uint16_t *boot_julie_frame(int f)
{
    f %= BOOT_JULIE_FRAMES;
    return (const uint16_t *)(_binary_boot_anim_julie_bin_start +
                              f * BOOT_JULIE_W * BOOT_JULIE_H * 2);
}
