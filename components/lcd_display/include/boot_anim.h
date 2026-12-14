/* 自动生成：tools/gen_boot_anim.py — 请勿手改 */
#pragma once

#include <stdint.h>

#define BOOT_PANDA_W      88
#define BOOT_PANDA_H      88
#define BOOT_PANDA_FRAMES 12
#define BOOT_MOTO_W       186
#define BOOT_MOTO_H       23
#define BOOT_MOTO_FRAMES  10
#define BOOT_RABBIT_W       88
#define BOOT_RABBIT_H       88
#define BOOT_RABBIT_FRAMES  3
#define BOOT_JULIE_W        186
#define BOOT_JULIE_H        23
#define BOOT_JULIE_FRAMES   10
/* 屏幕布局：左列 x=32（三张动画共用），右侧文字 x=126 / 126 */
/* 开机画面选择（NVS boot_anim）：0=关闭(品牌页) 1=小摩托 2=小兔子 */
#define BOOT_ANIM_OFF     0
#define BOOT_ANIM_MOTO    1
#define BOOT_ANIM_RABBIT  2

#define BOOT_PANDA_X      32
#define BOOT_MOTO_X      126
#define BOOT_RABBIT_X    32
#define BOOT_JULIE_X     126

const uint16_t *boot_panda_frame(int f);
const uint16_t *boot_moto_frame(int f);
const uint16_t *boot_rabbit_frame(int f);
const uint16_t *boot_julie_frame(int f);
