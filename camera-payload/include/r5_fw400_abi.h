/*
 * SPDX-License-Identifier: GPL-2.0-only
 *
 * Verified firmware ABI, entry points, function prototypes, and struct offsets
 * for Sony A7R V (ILCE-7RM5, stock firmware 4.00: Mira loader_emmc Ver.00.74,
 * Cetus cpapp-b.bin, Mira RTOS av-cam.bin, and Linux userspace libmpr.so).
 *
 * All addresses in this file are purely descriptive ABI/hook metadata used by
 * the Route A pure-RAM chainloader and Open Gate patchers. Zero proprietary
 * firmware bytes or cryptographic keys are stored here.
 */
#ifndef R5_FW400_ABI_H
#define R5_FW400_ABI_H

#include <stdint.h>

/* =========================================================================
 * 1. Mira (CXD90057) EXBL Header & BootROM Handoff Contract
 * ========================================================================= */
#define EXBL_HDR_VA                     0xFE040000ull
#define EXBL_HDR_BYTES                  0x800u
#define EXBL_HDR_SECS                   (EXBL_HDR_BYTES / 512u)

#define EXBL_OFF_START_SEC              0x68u
#define EXBL_OFF_LOAD_ADDR              0x6Cu
#define EXBL_OFF_ENTRY_ADDR             0x70u
#define EXBL_OFF_TOTAL_SIZE             0x74u
#define EXBL_OFF_BOOT0_FLAG             0x208u

#define LDRBKUP_VA                      0xFE048800ull
#define LDRBKUP_MAGIC_LE                0x42534B42u /* "BKSB" */

#define MIRA_HANDOFF_BASE               0xFE005000ull
#define MIRA_HANDOFF_BOOTDEV            0xFE005070ull
#define MIRA_HANDOFF_BOOTFLAG           0xFE005074ull
#define MIRA_SCU_BOOTPIN_STS            0xF1388F10ull
#define MIRA_BOOTROM_PIN_REG            0xF102F038ull

/* =========================================================================
 * 2. Mira loader_emmc.bin (Ver.00.74, AArch64 EL1, entry 0xFE049000)
 * ========================================================================= */
#define MIRA_LOADER_ENTRY_VA            0xFE049000u

/* RAM patch sites (strict pre-image verified) */
#define PATCH_WBI2_VA                   0xFE051304ull
#define PATCH_WBI2_ORIG                 0xB9400114u /* ldr w20, [x8] */
#define PATCH_WBI2_NEW                  0x52800034u /* mov w20, #1 (cldboot) */

#define PATCH_DBGLV_VA                  0xFE055CA8ull
#define PATCH_DBGLV_ORIG                0xB9400FE9u /* ldr w9, [sp, #0xc] */
#define PATCH_DBGLV_NEW                 0x528000C9u /* mov w9, #6 */

/* Ld Config REG -> send_krne_to_cetus hook: 0xFE04F474: bl #0xfe052f8c */
#define PATCH_PREKRNE_BL_VA             0xFE04F474ull
#define PATCH_PREKRNE_BL_ORIG           0x94000EC6u

/* Jmp2 Kernel pre-cache-clean hook: 0xFE04EB00: bl #0xfe04a2d0 */
#define PATCH_PREKERN_BL_VA             0xFE04EB00ull
#define PATCH_PREKERN_BL_ORIG           0x97FFEDF4u

/* Callable loader_emmc helper entry points & AArch64 AAPCS prototypes */
#define MIRA_CACHE_CLEAN_ALL_VA         0xFE04A2D0ull
#define MIRA_SEND_KRNE_VA               0xFE052F8Cull
#define MIRA_UDELAY_VA                  0xFE05B0DCull
#define MIRA_PCIE_LTSSM_VA              0xFE05B1A8ull
#define MIRA_PCIE_XLAT_ADDR_VA          0xFE05B1BCull
#define MIRA_PCIE_MAP_OUTBOUND_VA       0xFE0612B8ull

typedef void     (*r5_mira_cache_clean_all_fn)(void);
typedef void     (*r5_mira_send_krne_fn)(void *ctx);
typedef void     (*r5_mira_udelay_fn)(uint64_t us);
typedef uint32_t (*r5_mira_pcie_ltssm_fn)(void);
typedef uint64_t (*r5_mira_pcie_xlat_addr_fn)(uint64_t pci_addr);
typedef int      (*r5_mira_pcie_map_outbound_fn)(uint64_t pci_addr, uint64_t size);

/* =========================================================================
 * 3. Cetus (CXD90058) cpapp-b.bin (FW 4.00, Cortex-R7 Thumb-2)
 *    Loaded into Cetus DRAM at VA 0x00108000 (file offset = VA - 0x00108000)
 * ========================================================================= */
#define CPAPP_LOAD_VA                   0x00108000u
#define CP_CAVE_VA                      0x00BEF168u
#define CP_CAVE_OFF                     0x00AE7168u /* 3,736 zero bytes in .text */
#define CP_CAVE_PRE_OFF                 0x00AE7160u
#define CP_CAVE_PRE_MAGIC               0xE51FF004u

/* Cetus RAM globals & ParamSet / ImageParam struct offsets */
#define CPAPP_MAIN_TABLE_VA             0x01915B30u /* 8K +0x60/+0x68, 4K +0x80/+0x88 */
#define CPAPP_YUVBIT_VA                 0x0157AA6Cu /* 0 = 10-bit, 1 = 8-bit 4:2:0 */
#define CPAPP_WF_PARAM_BASE_VA          0x0164FD60u /* [0x0165D758 + 0x0C] */

#define CPAPP_PARAMSET_SHD_OFF          0x020u      /* shadow ParamSet offset from base */
#define CPAPP_PARAMSET_VD_OFF           0x6C0u      /* VD-latched ParamSet offset from base */
#define CPAPP_PARAMSET_MODE_OFF         0x01Cu      /* 0 = Movie, 1/2 = Still */
#define CPAPP_PARAMSET_MOVSIZE_OFF      0x07Cu      /* 1 = 8K, 3 = 4K, 6 = RAW HDMI */
#define CPAPP_PARAMSET_ASPECT_OFF       0x084u      /* 0 = 16:9, 2 = 3:2 */
#define CPAPP_PARAMSET_VD_ASPECT_OFF    0x744u      /* CPAPP_PARAMSET_VD_OFF + 0x84 */
#define CPAPP_IMGPARAM_ASPECT_OFF       0x458u      /* feeds WF, IDT/AF, SyncYCOut */

/* Key cpapp-b.bin Thumb-2 function entries & hook VAs (reference prototypes):
 *   void cpapp_set_movie_format(void *pkt);                 @ 0x0033D378 (hook 0x0033D55E)
 *   int  cpapp_wf_check_aspect(void *a0, void *wf, u32 a);  @ 0x004B53E0 (hook 0x004B53E2)
 *   void cpapp_sync_rc_calc2(void *ctx, ...);               @ 0x004B5CAC (hooks 0x004B605A, 0x004B60E6)
 *   void cpapp_image_param_sync(void *img_param);           @ 0x004A1210 (hook 0x004A1B3E)
 *   void cpapp_sync_ycout_set_pin(void *pin_cfg, ...);      @ 0x0013DA18
 *   void cpapp_vdf_set_vph_aspect(void *vdf, u32 aspect);   @ 0x001F1D60
 */
#define CPAPP_HOOK_SET_MOVIE_FORMAT_VA  0x0033D55Eu
#define CPAPP_FN_WF_CHECK_ASPECT_VA     0x004B53E0u
#define CPAPP_HOOK_WF_CHECK_ASPECT_VA   0x004B53E2u
#define CPAPP_HOOK_SYNCRC_2A_VA         0x004B605Au
#define CPAPP_HOOK_SYNCRC_2B_VA         0x004B60E6u
#define CPAPP_FN_IMAGEPARAM_SYNC_VA     0x004A1210u
#define CPAPP_HOOK_IMAGEPARAM_ASPECT_VA 0x004A1B3Eu
#define CPAPP_FN_SYNCYCOUT_SETPIN_VA    0x0013DA18u
#define CPAPP_FN_VDF_SET_ASPECT_VA      0x001F1D60u

/*
 * SLVS-EC error monitor Backup-flush / ElectrostaticError crash call site
 * inside 0x00380FAC (cpapp-b.bin .text):
 *   - VA 0x00381144 (file off 0x00279144): stock `bl 0x0095E046` (0xF77FF1DCu),
 *     which increments [0x0119E300] and flushes subsystem 0xbc to BACKUP.BIN
 *     (0x0095DE6A + 0x0095DEB6), followed by ElectrostaticError null-deref crash.
 *   - Safe-return bypass (0xBF00E014u = `b.n 0x00381170; nop`): skips both the
 *     0x0095E046 flash write and the crash, returning cleanly via stock 0x00381170.
 */
#define CPAPP_SLVSEC_ERR_HOOK_VA        0x00381144u
#define CPAPP_SLVSEC_ERR_HOOK_OFF       0x00279144u
#define CPAPP_SLVSEC_ERR_HOOK_ORIG      0xF77FF1DCu /* bl 0x0095E046 */
#define CPAPP_SLVSEC_ERR_SAFE_VA        0x00381170u /* stock non-crashing return path */
#define CPAPP_SLVSEC_ERR_SAFE_BRANCH    0xBF00E014u /* b.n 0x00381170; nop */

/*
 * Word-aligned RegMatrix col=11 (C11 4K 24p/30p idx=23/24) .rodata patch sites
 * (col=11 occupies byte[3] of each 4-byte word below; all VAs <= 0x01102DC8,
 * strictly disjoint from 0x0119E040..0x0119E33F Backup shadow):
 */
#define CPAPP_REGMAT_C11_R0_VA          0x011024C0u /* row 0, reg 0x0001 readout mode (orig 0x45) */
#define CPAPP_REGMAT_C11_R0_OFF         0x00FFA4C0u
#define CPAPP_REGMAT_C11_R2_VA          0x011024F0u /* row 2, reg 0x0005 WINWV_EN/ZAF (orig 0x04) */
#define CPAPP_REGMAT_C11_R2_OFF         0x00FFA4F0u
#define CPAPP_REGMAT_C11_R7_VA          0x01102568u /* row 7, reg 0x000E ZAF_WIN0     (orig 0x05) */
#define CPAPP_REGMAT_C11_R7_OFF         0x00FFA568u
#define CPAPP_REGMAT_C11_R8_VA          0x01102580u /* row 8, reg 0x0010 ZAF_WIN1     (orig 0x1C) */
#define CPAPP_REGMAT_C11_R8_OFF         0x00FFA580u
#define CPAPP_REGMATRIX_COL11_SEL_VA    0x01102DC8u /* modeoff[23] == 11 (0x0B) load sentinel */
#define CPAPP_REGMATRIX_COL11_SEL_OFF   0x00FFADC8u

_Static_assert((CPAPP_SLVSEC_ERR_HOOK_OFF + CPAPP_LOAD_VA) == CPAPP_SLVSEC_ERR_HOOK_VA,
               "CPAPP_SLVSEC_ERR_HOOK_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R0_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R0_VA,
               "CPAPP_REGMAT_C11_R0_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R2_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R2_VA,
               "CPAPP_REGMAT_C11_R2_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R7_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R7_VA,
               "CPAPP_REGMAT_C11_R7_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R8_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R8_VA,
               "CPAPP_REGMAT_C11_R8_OFF mismatch");
_Static_assert((CPAPP_REGMATRIX_COL11_SEL_OFF + CPAPP_LOAD_VA) == CPAPP_REGMATRIX_COL11_SEL_VA,
               "CPAPP_REGMATRIX_COL11_SEL_OFF mismatch");

/*
 * =========================================================================
 * ROUTE A RED-LINE FORBIDDEN RANGE (DO NOT WRITE): 0x0119E040..0x0119E33F
 * =========================================================================
 * Cetus DRAM 0x0119E040..0x0119E33F is NOT scratch RAM: it is the live NVRAM
 * shadow buffer for Sony BACKUP.BIN subsystem 0xbc (mapping tables at
 * 0x01102188 / 0x011021A0 / 0x011021B8):
 *   - 0x00BC0016 -> 0x0119E040 (0x100 B)
 *   - 0x00BC0017 -> 0x0119E140 (0x100 B)
 *   - 0x00BC0015 -> 0x0119E240 (0x80  B, factory stock all 0xFF)
 *   - 0x00BC0018 -> 0x0119E2C0 (0x40  B)
 *   - 0x00BC001C -> 0x0119E300 (0x40  B, factory stock all 0x00, SLVS-EC err)
 *
 * Writes to this range can be flushed to camera flash (nflasha2/BACKUP.BIN)
 * by BOTH normal power-off (0x0095CCFC -> 0x0095DE80) AND SLVS-EC error
 * handling (0x00381144 -> 0x0095E046 -> 0x0095DE6A + 0x0095DEB6).
 *
 * ALL Route A feature and probe payloads are STRICTLY FORBIDDEN from writing
 * anywhere in 0x0119E040..0x0119E33F. See docs/INCIDENT_ROUTE_A_BC0015.md.
 */

/* =========================================================================
 * 4. Mira RTOS av-cam.bin (FW 4.00, AArch64, loaded at DRAM 0x401000000)
 * ========================================================================= */
#define AVCAM_DRAM_BASE                 0x401000000ull
#define AVCAM_CC_BASE                   0x38CF54u   /* CreateCh table */
#define AVCAM_CC_STRIDE                 0x90u
#define AVCAM_ES_BASE                   0x3A53E4u   /* EncSetting table */
#define AVCAM_ES_STRIDE                 0x100u

/* Key av-cam.bin function & table offsets from AVCAM_DRAM_BASE */
#define AVCAM_OFF_PIN_ASPECT_MAP        0x163B7Cu   /* Pin.aspect -> 0xFF (ignored by REC) */
#define AVCAM_OFF_DFS_TIER1             0x16A4B0u
#define AVCAM_OFF_DFS_TIER2             0x178FE0u
#define AVCAM_OFF_IMOLA_QUEUE           0x1A2D5Cu
#define AVCAM_OFF_CREATE_CH_LOOKUP      0x22311Cu
#define AVCAM_OFF_IMOLA_YCPIN_CHECK     0x249C1Cu
#define AVCAM_OFF_AVC_SEI_STUFF         0x279A20u
#define AVCAM_OFF_AVC_SIZE_TABLE        0x353F50u
#define AVCAM_OFF_CLIP_TABLE            0x38ADD8u   /* convert_ext_isp_clip_size */

/* =========================================================================
 * 5. Mira Linux INITRD.IMG (ext2, loaded at DRAM 0x408000000)
 * ========================================================================= */
#define INITRD_DRAM_BASE                0x408000000ull
#define INITRD_SB_MAGIC_OFF             0x000438ull
#define INITRD_INO126_OFF               0x009E80ull /* /sbin/initrc/setup_console */
#define INITRD_INO127_OFF               0x009F00ull /* /sbin/initrc/insmod_drv2   */
#define INITRD_INO128_OFF               0x009F80ull /* /sbin/initrc/setup_rootfs  */
#define INITRD_INO126_BLK0_IDX          0x1071u     /* 0x41C400 / 1024 */
#define INITRD_INO126_BLK1_IDX          0x1072u     /* 0x41C800 / 1024 */
#define INITRD_INO127_BLK0_IDX          0x1073u     /* 0x41CC00 / 1024 */
#define INITRD_INO127_BLK1_IDX          0x1074u     /* 0x41D000 / 1024 */
#define INITRD_INO128_BLK0_IDX          0x1075u     /* 0x41D400 / 1024 */
#define INITRD_INO126_DATA_OFF          0x41C400ull /* 4096 B contiguous w/ ino127 */
#define INITRD_INO128_DATA_OFF          0x41D400ull /* 1024 B single block */
#define INITRD_SR_EXEC_OFF              358u        /* "\texec busybox chroot" */

/* =========================================================================
 * 6. Linux Userspace /usr/lib/libmpr.so & appFw.so (FW 4.00, AArch64)
 * ========================================================================= */
#define LIBMPR_OFF_XAVCS_MOVIE_READER   0x10D054u
#define LIBMPR_OFF_CONVERT_VPC_TO_LEVEL 0x117388u   /* XavcsMovieWriter::ConvertVPCToLevel */
#define LIBMPR_OFF_GET_RES_FROM_VCODEC  0x185270u   /* GetResolutionFromVideoCodecType */
#define LIBMPR_OFF_TRANS_ASPECT_STR     0x187E88u   /* TransAspectRatio2String */
#define LIBMPR_OFF_CONV_RES_ENUM        0x2222A8u   /* ConvertSizeToResolutionEnum */
#define LIBMPR_OFF_GET_LEVEL_IDC        0x2225F0u   /* GetLevelIdc */
#define LIBMPR_OFF_CONV_WRITER_PARAM    0x222A34u   /* ConvWriterParam */
#define LIBMPR_OFF_BUILD_VIDEO_STSD     0x223FDCu   /* BuildVideoStsd */
#define LIBMPR_OFF_GET_VPRF_PROFILE     0x22562Cu   /* GetVprfProfile */
#define LIBMPR_OFF_GET_VPRF_SAR         0x225BF8u   /* GetVprfSar */
#define LIBMPR_OFF_NRTMETA_MAKE_KEY1    0x2456ACu   /* NrtMeta std::map key builder */
#define LIBMPR_OFF_NRTMETA_MAP_INIT     0x24E1ACu   /* NrtMeta profile map init */
#define LIBMPR_OFF_NRTMETA_LOOKUP       0x2503DCu   /* NrtMeta XML profile lookup */
#define LIBMPR_OFF_VIDEO_PARAM_COMB     0x2D168Cu   /* g_videoParamComb[2/4/5/7/9] */
#define LIBMPR_OFF_STR_3840             0x2D6380u   /* .rodata "3840" */
#define LIBMPR_OFF_STR_3840_2160        0x2D6485u   /* .rodata "3840_2160" */
#define LIBMPR_OFF_STR_16_9             0x2D64B6u   /* .rodata "16:9" */

#define APPFW_OFF_SET_MOVIE_FORMAT_WRP  0x35074BCu  /* packet[18]: 0=10-bit, 1=8-bit */
#define APPFW_OFF_SET_MOVIE_FORMAT_BLD  0x35651B0u

#endif /* R5_FW400_ABI_H */
