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
#define CP_CAVE_FREE_VA                 0x00BEF264u /* free zero padding after MVP-1 caves */
#define CP_CAVE_END_VA                  0x00BF0000u /* end of .text zero cave (3,484 B free) */
#define CP_CAVE_PRE_OFF                 0x00AE7160u
#define CP_CAVE_PRE_MAGIC               0xE51FF004u

/* Cetus RAM globals & ParamSet / ImageParam struct offsets */
#define CPAPP_MAIN_TABLE_VA             0x01915B30u /* 8K +0x60/+0x68, 4K +0x80/+0x88 */
#define CPAPP_YUVBIT_VA                 0x0157AA6Cu /* 0 = 10-bit, 1 = 8-bit 4:2:0 */
#define CPAPP_PARAMSET_MGR_VA           0x0165D758u /* [0x0165D758 + 0x0C] == CPAPP_WF_PARAM_BASE_VA */
#define CPAPP_WF_PARAM_BASE_VA          0x0164FD60u /* *(uint32_t *)(0x0165D758 + 0x0C) */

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
 *   void *cpapp_lookup_sensor_desc(void *req);              @ 0x002665C0 (hook 0x002665DC)
 *   int  cpapp_imager_mode_to_idx(u32 mode);                @ 0x00960B5Eu (hook 0x00960B5C)
 *   void cpapp_imager_drvparam(void *ctrl, ...);            @ 0x0095F9C0 (hooks 0x0095F9E4..0x0095FA4C)
 *   void *cpapp_imager_get_ctrl(u32 idx);                   @ 0x0095CACC
 *   int  cpapp_imager_set_mode_req(void *ctrl, u32 mode);   @ 0x0095CC0C
 *   int  cpapp_imager_chk_active(u32 mode);                 @ 0x0095DCD2
 *   int  cpapp_imx451_set_mode(void *ctrl, ...);            @ 0x00383018
 *   int  cpapp_imx451_execute(void *ctrl, ...);             @ 0x00383B18
 *   void cpapp_log_printf(u32 cat, u32 tag, u32 lvl, u32 code, ...); @ 0x00B0DE92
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
 * Unified In-Place Plan A C01 (3168x2112 1.0x FF 3:2 readout, TotH=3200):
 *   GetInfo / ImgModeDefaultParam / ConvertImagerMode / Still LiveView stay
 *   100% stock; 8-bit & 10-bit 4K Movie are unified (NO CPAPP_YUVBIT_VA split):
 *     - 0x002665DC -> cave_2665dc: returns C01 s0/s1 (0x00C23EB0/0x00C24A68) for 0x0820/0x0880/0x08C0
 *     - 0x00266C20 -> cave_266c20: returns zaf_c01 (0x00C25620) for 0x0820/0x0880/0x08C0
 *     - ImagerDrvParam idx=21/23/24 (0x0820/0x0880/0x08C0) + RegMatrix selector
 *       (0x01102DC0/C8/CC -> unmodified stock col=1, Reg 0x0001 = 0x49 native
 *       11-bit 0x010B full 33-block 2112-line readout; RegMatrix col=11 body left
 *       100% untouched; Table +68 TC[4] kept at stock 1000 = 0x03E8; all patched
 *       VAs <= 0x01102DCF, far below 0x0119E040 Backup shadow)
 *     - Safe fallbacks: Active EIS (0x2820/0x2880/0x28C0) -> IBIS; APS-C 4K -> FF
 */
#define CPAPP_HOOK_LOOKUP_DESC_VA       0x002665DCu /* -> cave_2665dc */
#define CPAPP_HOOK_266C20_VA            0x00266C20u /* -> cave_266c20 */
#define CPAPP_FN_IMAGER_REGS_COL_VA     0x0095F462u /* C_ImagerCtrl_IMX451 RegMatrix col selector */

#define CPAPP_HOOK_APSC_08C1_OFF        0x00398B24u /* VA 0x004A0B24: APS-C 0x08C1 -> FF */
#define CPAPP_HOOK_EIS_08C0_OFF         0x00398B3Eu /* VA 0x004A0B3E: Active EIS -> IBIS (u32 @ 0x00398B40) */
#define CPAPP_HOOK_APSC_0881_OFF        0x00398CE0u /* VA 0x004A0CE0: APS-C 0x0881 -> FF */
#define CPAPP_HOOK_EIS_0880_OFF         0x00398D10u /* VA 0x004A0D10: Active EIS -> IBIS */
#define CPAPP_HOOK_APSC_0821_OFF        0x009EF9DCu /* VA 0x00AF79DC: APS-C 0x0821 -> FF */
#define CPAPP_HOOK_EIS_0820_OFF         0x009EFA26u /* VA 0x00AF7A26: Active EIS -> IBIS (u32 @ 0x009EFA28) */

/* C01 .rodata descriptor & ZAF cave inside cpapp-b.bin (0x00C23EB0..0x00C25B00) */
#define CPAPP_C01_RO_CAVE_VA            0x00C23EB0u
#define CPAPP_C01_RO_CAVE_OFF           0x00B1BEB0u /* 0x1C50 zero bytes used of 0x2080 available (0x00B1BEA4..0x00B1DF24) */
#define CPAPP_C01_DESC_S0_OFF           0x00B1BEB0u /* VA 0x00C23EB0, 0xBB8 B (from 0x00C0BEE0) */
#define CPAPP_C01_DESC_S1_OFF           0x00B1CA68u /* VA 0x00C24A68, 0xBB8 B (from 0x00C0CA98) */
#define CPAPP_C01_ZAF_RO_CAVE_OFF       0x00B1D620u /* VA 0x00C25620: z0 @ +0x000, nz @ +0x270 (0x4E0 B) */
#define CPAPP_C01_ZAF_RO_CAVE_VA        0x00C25620u
#define CPAPP_ZAF_C01_SRC_OFF           0x00C25AE8u /* VA 0x00D2DAE8 (5020_z0 + 5020_nz contiguous 0x4E0 B) */
#define CPAPP_C01_RO_CAVE_END_OFF       0x00B1DB00u /* VA 0x00C25B00 (within 0x00C25F24 zero cave) */

_Static_assert((CPAPP_C01_RO_CAVE_OFF + CPAPP_LOAD_VA) == CPAPP_C01_RO_CAVE_VA,
               "CPAPP_C01_RO_CAVE_OFF + CPAPP_LOAD_VA must equal 0x00C23EB0");
_Static_assert((CPAPP_C01_DESC_S0_OFF + CPAPP_LOAD_VA) == 0x00C23EB0u,
               "CPAPP_C01_DESC_S0_OFF + CPAPP_LOAD_VA must equal 0x00C23EB0");
_Static_assert((CPAPP_C01_DESC_S1_OFF + CPAPP_LOAD_VA) == 0x00C24A68u,
               "CPAPP_C01_DESC_S1_OFF + CPAPP_LOAD_VA must equal 0x00C24A68");
_Static_assert((CPAPP_C01_ZAF_RO_CAVE_OFF + CPAPP_LOAD_VA) == CPAPP_C01_ZAF_RO_CAVE_VA,
               "CPAPP_C01_ZAF_RO_CAVE_OFF + CPAPP_LOAD_VA must equal 0x00C25620");
_Static_assert((CPAPP_C01_ZAF_RO_CAVE_OFF + 0x4E0u) == CPAPP_C01_RO_CAVE_END_OFF,
               "CPAPP_C01_ZAF_RO_CAVE_OFF + 0x4E0u must equal CPAPP_C01_RO_CAVE_END_OFF");

/* IMX451 sensor drive mode IDs & Table A/F/H0/H1/RegMatrix indices */
#define CPAPP_SMODE_C01_5020            0x5020u /* idx 5:  C01 3168x2112 3x3 3:2 50p/60p */
#define CPAPP_SMODE_C01_5002            0x5002u /* idx 12: C01 3168x2112 3x3 3:2 */
#define CPAPP_SMODE_0820                0x0820u /* idx 21 (synthetic C01 idx 37 when yuvbit==0) */
#define CPAPP_SMODE_C11_0880            0x0880u /* idx 23 (synthetic C01 idx 38 when yuvbit==0) */
#define CPAPP_SMODE_C11_08C0            0x08C0u /* idx 24 (synthetic C01 idx 39 when yuvbit==0) */

#define CPAPP_SMODE_IDX_5020            5u
#define CPAPP_SMODE_IDX_5002            12u
#define CPAPP_SMODE_IDX_0820            21u
#define CPAPP_SMODE_IDX_0880            23u
#define CPAPP_SMODE_IDX_08C0            24u
#define CPAPP_SMODE_IDX_C01_60P         37u
#define CPAPP_SMODE_IDX_C01_30P         38u
#define CPAPP_SMODE_IDX_C01_24P         39u

/* C_ImagerCtrl_IMX451 methods, sensor/mode tables & TOPPERS logging globals */
#define CPAPP_FN_IMX451_SETMODE_VA      0x00383018u
#define CPAPP_FN_IMX451_EXECUTE_VA      0x00383B18u
#define CPAPP_FN_IMAGER_GET_CTRL_VA     0x0095CACCu
#define CPAPP_FN_IMAGER_SET_MODE_VA     0x0095CC0Cu
#define CPAPP_FN_IMAGER_CHK_ACTIVE_VA   0x0095DCD2u
#define CPAPP_FN_IMAGER_MODE_TO_IDX_VA  0x00960B5Eu
/* Backward-compatible alias for legacy callers referencing the old misnamed macro */
#define CPAPP_FN_IMAGER_DRVPARAM_VA     CPAPP_FN_IMAGER_MODE_TO_IDX_VA
#define CPAPP_LOG_FN_VA                 0x00B0DE92u /* TOPPERS/UIPC + ring logger */
#define CPAPP_LOG_RING_PTR_VA           0x0192DCA0u

#define CPAPP_ZAF_ROI_PTR_TBL_VA        0x00D2DAE8u /* ZAF ROI geometry pointer table */
/*
 * Dual-pipe DPC (defect-pixel correction), PDAF/DDX LUT, & runtime Static/Dynamic DPC ABI:
 *   - 0x00D5840C (CPAPP_DPC_DDX_LUT_VA): dual-pipe PDAF/periodic-pixel DDX LUT
 *     horizontal/vertical start table (0x0820/0x0880/0x08C0 @ 0x00D5847C/94/A0).
 *     Stock formula: x0_q = (crop_x + 2) / 4, x1_q = x0_q + (s1[+8] - s0[+8]) / 4,
 *     y = 4. For M1 C01 crop_x=54 (SSIF +0x33C=64), s0[+8]=8, s1[+8]=1248:
 *     x0_q = 14 (0x000E), x1_q = 324 (0x0144) -> {0x000E0202u, 0x00040144u}.
 *   - 0x00DB3770 (CPAPP_IMAGER_DRV_PARAM_20_VA): DEFDET.BIN + 0x02B1 bad-pixel
 *     crop origin & timing flags (20 B/idx; idx=21/23/24 word+4 @ 0x00DB3918/40/54).
 *     Stock 3x3 law: crop_x = SSIF(+0x33C) - 10; for SSIF +0x33C = 64 -> crop_x = 54
 *     (0x0036), crop_y = 4 -> 0x00040036u.
 *   - Dynamic DPC curve selector: 0x00380DBC (hook @ 0x00380E3E -> returns 3x3 curve
 *     index 2 for 0x0820/0x0880/0x08C0).
 *   - Static DPC (DEFDET.BIN + 0x02B1 learned hot pixels) runtime conversion pipeline:
 *       * 0x00353FDC: DEFDET/0x02B1 table lookup (hooked to return read-only Slot 0)
 *       * 0x0089CA12: `bl 0x0075943A` static DPC dispatch site (hooked with dual lock:
 *                     bit 23 == 0 && width == 0 -> runs 1x1->3x3 ConvThin rm=18 into
 *                     non-persistent DDX SRAM, 76 KB x 2, zero Backup writes)
 *       * 0x00352A08: defect table unpack
 *       * 0x00351BEC: ConvThin (rm=18, 1x1 -> 3x3 coordinate conversion)
 *       * 0x00352BDC: defect table pack
 *       * 0x0075943A: DDX SRAM DMA loader
 *       * 0x00759534: DDX offset calculator
 *   - Hardware DDX instance map table @ 0x00D1274C (3 instances):
 *       * [0]: MMIO 0xF3410000 -> SRAM 0xFF080000 (192 KiB)
 *       * [1]: MMIO 0xF3510000 -> SRAM 0xFF0B0000 (192 KiB)
 *       * [2]: MMIO 0xF3C10000 -> SRAM 0xFF000000 (128 KiB)
 */
#define CPAPP_HOOK_DEFDET_LOOKUP_VA     0x00353FDCu /* DEFDET/0x02B1 slot lookup hook */
#define CPAPP_FN_DYN_DPC_CURVE_VA       0x00380DBCu /* dynamic DPC curve index resolver */
#define CPAPP_HOOK_DYN_DPC_CURVE_VA     0x00380E3Eu /* dynamic DPC curve index hook (3x3 curve 2) */
#define CPAPP_HOOK_STATIC_DPC_DMA_VA    0x0089CA12u /* bl 0x0075943A static DPC dispatch site */
#define CPAPP_FN_DPC_UNPACK_VA          0x00352A08u /* static DPC table unpack */
#define CPAPP_FN_DPC_CONVTHIN_VA        0x00351BECu /* static DPC ConvThin (rm=18) */
#define CPAPP_FN_DPC_PACK_VA            0x00352BDCu /* static DPC table pack */
#define CPAPP_FN_DDX_SRAM_DMA_VA        0x0075943Au /* hardware DDX SRAM DMA transfer */
#define CPAPP_FN_DDX_OFFSET_VA          0x00759534u /* hardware DDX SRAM offset helper */
#define CPAPP_DDX_INSTANCE_TBL_VA       0x00D1274Cu /* 3 HW DDX instances (0xF341/F351/F3C1) */
#define CPAPP_DDX0_MMIO_VA              0xF3410000u /* -> SRAM 0xFF080000 (192 KiB) */
#define CPAPP_DDX0_SRAM_VA              0xFF080000u
#define CPAPP_DDX0_SRAM_SIZE            0x00030000u
#define CPAPP_DDX1_MMIO_VA              0xF3510000u /* -> SRAM 0xFF0B0000 (192 KiB) */
#define CPAPP_DDX1_SRAM_VA              0xFF0B0000u
#define CPAPP_DDX1_SRAM_SIZE            0x00030000u
#define CPAPP_DDX2_MMIO_VA              0xF3C10000u /* -> SRAM 0xFF000000 (128 KiB) */
#define CPAPP_DDX2_SRAM_VA              0xFF000000u
#define CPAPP_DDX2_SRAM_SIZE            0x00020000u
#define CPAPP_DPC_DDX_LUT_VA            0x00D5840Cu /* dual-pipe PDAF/DDX LUT start coords */
#define CPAPP_TABLE_A_VA                0x00DB36DCu /* drive_mode ID table (u32[idx]) */
#define CPAPP_IMAGER_DRV_PARAM_20_VA    0x00DB3770u /* +20 DEFDET crop origin & timing (20 B/idx) */
#define CPAPP_TABLE_F_VA                0x00DB3A54u /* +36 mode desc (type,bin,svr,bits) */
#define CPAPP_TABLE_H0_VA               0x00DB401Cu /* +44 60Hz (HMAX,VMAX) timing table */
#define CPAPP_TABLE_H1_VA               0x00DB4394u /* +48 50Hz (HMAX,VMAX) timing table */
#define CPAPP_IMAGER_DRV_PARAM_52_VA    0x00EA46C6u /* +52 sensor window/ROI table (38 B/idx) */
#define CPAPP_TABLE_I1_VA               0x00EA4C44u /* +56 sensor table (38 B/idx) */
#define CPAPP_IMAGER_DRV_PARAM_32_VA    0x00EA51C2u /* +32 crop/gain params (14 B/idx) */
#define CPAPP_IMAGER_DRV_PARAM_68_VA    0x00EA53C8u /* +68 timing/blanking params (18 B/idx) */
#define CPAPP_P2S_PAGE0_TBL_VA          0x011021D8u /* Page 0 register address list */
#define CPAPP_P2S_PAGE3_TBL_VA          0x011021ECu /* Page 3 register address list */
#define CPAPP_REGMATRIX_VA              0x011024B4u /* IMX451 RegMatrix (reg x mode_off) */
#define CPAPP_REGMATRIX_MODEOFF_VA      0x01102D6Cu /* drive_mode_idx -> RegMatrix col */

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
#define CPAPP_REGMAT_C11_R0_VA          0x011024C0u /* row 0, reg 0x0001 readout mode   (orig 0x45) */
#define CPAPP_REGMAT_C11_R0_OFF         0x00FFA4C0u
#define CPAPP_REGMAT_C11_R2_VA          0x011024F0u /* row 2, reg 0x0005 WINWV_EN/ZAF   (orig 0x04) */
#define CPAPP_REGMAT_C11_R2_OFF         0x00FFA4F0u
#define CPAPP_REGMAT_C11_R3_VA          0x01102508u /* row 3, reg 0x0006 WINWV_ST[7:0]  (orig 0x47, word 0x4745DBDD) */
#define CPAPP_REGMAT_C11_R3_OFF         0x00FFA508u
#define CPAPP_REGMAT_C11_R4_VA          0x01102520u /* row 4, reg 0x0007 WINWV_ST[15:8] (orig 0x00, word 0x00040505) */
#define CPAPP_REGMAT_C11_R4_OFF         0x00FFA520u
#define CPAPP_REGMAT_C11_R5_VA          0x01102538u /* row 5, reg 0x0008 WINWV_SZ[7:0]  (orig 0x7A, word 0x7A3D614B) */
#define CPAPP_REGMAT_C11_R5_OFF         0x00FFA538u
#define CPAPP_REGMAT_C11_R6_VA          0x01102550u /* row 6, reg 0x0009 WINWV_SZ[15:8] (orig 0x0C, word 0x0C040102) */
#define CPAPP_REGMAT_C11_R6_OFF         0x00FFA550u
#define CPAPP_REGMAT_C11_R7_VA          0x01102568u /* row 7, reg 0x000E ZAF_WIN0       (orig 0x05) */
#define CPAPP_REGMAT_C11_R7_OFF         0x00FFA568u
#define CPAPP_REGMAT_C11_R8_VA          0x01102580u /* row 8, reg 0x0010 ZAF_WIN1       (orig 0x1C) */
#define CPAPP_REGMAT_C11_R8_OFF         0x00FFA580u
#define CPAPP_REGMAT_C11_R10_VA         0x011025B0u /* row 10, reg 0x0019 (orig 0x42, word 0x42424745) */
#define CPAPP_REGMAT_C11_R10_OFF        0x00FFA5B0u
#define CPAPP_REGMATRIX_COL11_SEL_VA    0x01102DC8u /* modeoff[23] == 11 (0x0B) load sentinel */
#define CPAPP_REGMATRIX_COL11_SEL_OFF   0x00FFADC8u

_Static_assert((CPAPP_SLVSEC_ERR_HOOK_OFF + CPAPP_LOAD_VA) == CPAPP_SLVSEC_ERR_HOOK_VA,
               "CPAPP_SLVSEC_ERR_HOOK_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R0_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R0_VA,
               "CPAPP_REGMAT_C11_R0_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R2_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R2_VA,
               "CPAPP_REGMAT_C11_R2_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R3_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R3_VA,
               "CPAPP_REGMAT_C11_R3_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R4_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R4_VA,
               "CPAPP_REGMAT_C11_R4_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R5_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R5_VA,
               "CPAPP_REGMAT_C11_R5_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R6_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R6_VA,
               "CPAPP_REGMAT_C11_R6_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R7_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R7_VA,
               "CPAPP_REGMAT_C11_R7_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R8_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R8_VA,
               "CPAPP_REGMAT_C11_R8_OFF mismatch");
_Static_assert((CPAPP_REGMAT_C11_R10_OFF + CPAPP_LOAD_VA) == CPAPP_REGMAT_C11_R10_VA &&
               (CPAPP_REGMAT_C11_R10_VA & 3u) == 0u &&
               CPAPP_REGMAT_C11_R10_VA < 0x0119E040u,
               "CPAPP_REGMAT_C11_R10_OFF/alignment/Backup-bound mismatch");
_Static_assert((CPAPP_REGMATRIX_COL11_SEL_OFF + CPAPP_LOAD_VA) == CPAPP_REGMATRIX_COL11_SEL_VA,
               "CPAPP_REGMATRIX_COL11_SEL_OFF mismatch");

/*
 * Plan B Phase-2 pure-RAM PDAF-sync & single-frame vertical height expansion
 * .rodata ABI sites for C11 (0x0880 / 0x08C0, idx=23/24, Reg 0x0001 = 0x45).
 * All VAs are strictly < 0x0119E040 (disjoint from Backup subsystem 0xbc shadow).
 */
#define CPAPP_DDX_PDAF_0880_VA          0x00D58498u /* orig 0x00FA01F9u (hi16 = y_pdaf 250) */
#define CPAPP_DDX_PDAF_0880_OFF         (CPAPP_DDX_PDAF_0880_VA - CPAPP_LOAD_VA)
#define CPAPP_DDX_PDAF_08C0_VA          0x00D584A4u /* orig 0x00FA01F9u (hi16 = y_pdaf 250) */
#define CPAPP_DDX_PDAF_08C0_OFF         (CPAPP_DDX_PDAF_08C0_VA - CPAPP_LOAD_VA)

#define CPAPP_SC_0880_S0_VA             0x00D15650u /* 0x0880/0x08C0 ScTable stripe 0 (+0x004 = 0x0A900A70u) */
#define CPAPP_SC_0880_S0_OFF            (CPAPP_SC_0880_S0_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S1_VA             0x00D16208u /* 0x0880/0x08C0 ScTable stripe 1 (+0x004 = 0x0A900AF0u) */
#define CPAPP_SC_0880_S1_OFF            (CPAPP_SC_0880_S1_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S0_004_EXPECT     0x0A900A70u
#define CPAPP_SC_0880_S1_004_EXPECT     0x0A900AF0u

#define CPAPP_SC_0880_S0_784_VA         0x00D15DD4u /* s0+0x784 H_st:V_st   (orig 0x11891189u) */
#define CPAPP_SC_0880_S0_784_OFF        (CPAPP_SC_0880_S0_784_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S0_78C_VA         0x00D15DDCu /* s0+0x78C V_init_ph   (orig 0x00001521u) */
#define CPAPP_SC_0880_S0_78C_OFF        (CPAPP_SC_0880_S0_78C_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S0_95C_VA         0x00D15FACu /* s0+0x95C y_pdaf hi16 (orig 0x00FA0101u) */
#define CPAPP_SC_0880_S0_95C_OFF        (CPAPP_SC_0880_S0_95C_VA - CPAPP_LOAD_VA)

#define CPAPP_SC_0880_S1_784_VA         0x00D1698Cu /* s1+0x784 H_st:V_st   (orig 0x11891189u) */
#define CPAPP_SC_0880_S1_784_OFF        (CPAPP_SC_0880_S1_784_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S1_78C_VA         0x00D16994u /* s1+0x78C V_init_ph   (orig 0x00001521u) */
#define CPAPP_SC_0880_S1_78C_OFF        (CPAPP_SC_0880_S1_78C_VA - CPAPP_LOAD_VA)
#define CPAPP_SC_0880_S1_95C_VA         0x00D16B64u /* s1+0x95C y_pdaf hi16 (orig 0x00FA0101u) */
#define CPAPP_SC_0880_S1_95C_OFF        (CPAPP_SC_0880_S1_95C_VA - CPAPP_LOAD_VA)

#define CPAPP_DEFDET_0880_Y_VA          0x00DB3940u /* DEFDET idx=23 crop_y hi16 (orig 0x00F8000Au) */
#define CPAPP_DEFDET_0880_Y_OFF         (CPAPP_DEFDET_0880_Y_VA - CPAPP_LOAD_VA)
#define CPAPP_DEFDET_08C0_Y_VA          0x00DB3954u /* DEFDET idx=24 crop_y hi16 (orig 0x00F8000Au) */
#define CPAPP_DEFDET_08C0_Y_OFF         (CPAPP_DEFDET_08C0_Y_VA - CPAPP_LOAD_VA)

#define CPAPP_TABLE_E_I23_Y_VA          0x00EA530Cu /* Table E idx=23 opt_y lo16 (orig 0x00E2023Eu) */
#define CPAPP_TABLE_E_I23_Y_OFF         (CPAPP_TABLE_E_I23_Y_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_E_I24_Y_VA          0x00EA5318u /* Table E idx=24 opt_y hi16 (orig 0x023E0032u) */
#define CPAPP_TABLE_E_I24_Y_OFF         (CPAPP_TABLE_E_I24_Y_VA - CPAPP_LOAD_VA)

#define CPAPP_TABLE_I0_I23_H_VA         0x00EA4A48u /* Table I0 idx=23 ActiveH hi16 (orig 0x0A70000Au) */
#define CPAPP_TABLE_I0_I23_H_OFF        (CPAPP_TABLE_I0_I23_H_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_I0_I24_H_VA         0x00EA4A70u /* Table I0 idx=24 ActiveH lo16 (orig 0x000A0A70u) */
#define CPAPP_TABLE_I0_I24_H_OFF        (CPAPP_TABLE_I0_I24_H_VA - CPAPP_LOAD_VA)

#define CPAPP_TABLE_L_I23_R19_VA        0x00EA5568u /* Table L idx=23 u16[2] Reg 0x0019 hi16 (orig 0x0042000Au) */
#define CPAPP_TABLE_L_I23_R19_OFF       (CPAPP_TABLE_L_I23_R19_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_L_I23_RD_VA         0x00EA5574u /* Table L idx=23 RdLines (orig 0x05710571u) */
#define CPAPP_TABLE_L_I23_RD_OFF        (CPAPP_TABLE_L_I23_RD_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_L_I24_R19_VA        0x00EA557Cu /* Table L idx=24 u16[2] Reg 0x0019 lo16 (orig 0x000C0042u) */
#define CPAPP_TABLE_L_I24_R19_OFF       (CPAPP_TABLE_L_I24_R19_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_L_I24_RD0_VA        0x00EA5584u /* Table L idx=24 RdLines hi16 (orig 0x05710000u) */
#define CPAPP_TABLE_L_I24_RD0_OFF       (CPAPP_TABLE_L_I24_RD0_VA - CPAPP_LOAD_VA)
#define CPAPP_TABLE_L_I24_RD1_VA        0x00EA5588u /* Table L idx=24 RdLines lo16 (orig 0x00080571u) */
#define CPAPP_TABLE_L_I24_RD1_OFF       (CPAPP_TABLE_L_I24_RD1_VA - CPAPP_LOAD_VA)

_Static_assert(CPAPP_DDX_PDAF_0880_VA < 0x0119E040u && CPAPP_DDX_PDAF_08C0_VA < 0x0119E040u &&
               CPAPP_SC_0880_S0_VA < 0x0119E040u && CPAPP_SC_0880_S1_VA < 0x0119E040u &&
               CPAPP_SC_0880_S1_95C_VA < 0x0119E040u && CPAPP_DEFDET_08C0_Y_VA < 0x0119E040u &&
               CPAPP_TABLE_E_I24_Y_VA < 0x0119E040u && CPAPP_TABLE_I0_I24_H_VA < 0x0119E040u &&
               CPAPP_TABLE_L_I23_R19_VA < 0x0119E040u && CPAPP_TABLE_L_I24_R19_VA < 0x0119E040u &&
               CPAPP_TABLE_L_I24_RD1_VA < 0x0119E040u &&
               (CPAPP_TABLE_L_I23_R19_VA & 3u) == 0u && (CPAPP_TABLE_L_I24_R19_VA & 3u) == 0u,
               "All Plan B Phase-2/2b target VAs must be 4-byte aligned and < 0x0119E040 Backup shadow");
_Static_assert((CPAPP_SC_0880_S0_VA + 0x784u) == CPAPP_SC_0880_S0_784_VA &&
               (CPAPP_SC_0880_S0_VA + 0x78Cu) == CPAPP_SC_0880_S0_78C_VA &&
               (CPAPP_SC_0880_S0_VA + 0x95Cu) == CPAPP_SC_0880_S0_95C_VA &&
               (CPAPP_SC_0880_S1_VA + 0x784u) == CPAPP_SC_0880_S1_784_VA &&
               (CPAPP_SC_0880_S1_VA + 0x78Cu) == CPAPP_SC_0880_S1_78C_VA &&
               (CPAPP_SC_0880_S1_VA + 0x95Cu) == CPAPP_SC_0880_S1_95C_VA,
               "ScTable 0x0880 s0/s1 sub-offset mismatch");

/* Isolated Mode 12 (0x5002) 24p (23.976 fps) timing override VAs (.rodata) */
#define CPAPP_TABLE_F_M12_SVR_VA        0x00DB3BACu /* Table F[12]+0x08: u16 svr 1->2 */
#define CPAPP_TABLE_H0_M12_VMAX0_VA     0x00DB4140u /* Table H0[12]+0x04: VMAX 2310->2888 */
#define CPAPP_TABLE_H0_M12_VMAX1_VA     0x00DB414Cu /* Table H0[12]+0x10: VMAX 2310->2888 */

/*
 * =========================================================================
 * ROUTE A RED-LINE FORBIDDEN RANGES (DO NOT WRITE):
 *   1. 0x0119E040..0x0119E33F — BACKUP.BIN subsystem 0xbc shadow buffer
 *   2. 0x01E50710..0x01EC740F — BACKUP.BIN item 0x02B1 learned hot-pixel shadow
 *   3. 0x01EC7410..0x01EC9950 — BACKUP.BIN defect/DPC metadata shadow buffer
 * =========================================================================
 * 1) Cetus DRAM 0x0119E040..0x0119E33F is NOT scratch RAM: it is the live NVRAM
 *    shadow buffer for Sony BACKUP.BIN subsystem 0xbc (mapping tables at
 *    0x01102188 / 0x011021A0 / 0x011021B8):
 *      - 0x00BC0016 -> 0x0119E040 (0x100 B)
 *      - 0x00BC0017 -> 0x0119E140 (0x100 B)
 *      - 0x00BC0015 -> 0x0119E240 (0x80  B, factory stock all 0xFF)
 *      - 0x00BC0018 -> 0x0119E2C0 (0x40  B)
 *      - 0x00BC001C -> 0x0119E300 (0x40  B, factory stock all 0x00, SLVS-EC err)
 *    Writes to this range can be flushed to camera flash (nflasha2/BACKUP.BIN)
 *    by BOTH normal power-off (0x0095CCFC -> 0x0095DE80) AND SLVS-EC error
 *    handling (0x00381144 -> 0x0095E046 -> 0x0095DE6A + 0x0095DEB6).
 *
 * 2) Cetus DRAM 0x01E50710..0x01EC740F (0x02B1 learned hot-pixel table) and
 *    0x01EC7410..0x01EC9950 are ALSO Backup NVRAM shadow buffers:
 *    Route A payloads are STRICTLY FORBIDDEN from writing anywhere in these
 *    ranges; ONLY pure read-only reads of Slot 0 are permitted (runtime 1x1->3x3
 *    conversion writes exclusively to non-persistent hardware DDX SRAM).
 *
 * ALL Route A feature and probe payloads are STRICTLY FORBIDDEN from writing
 * to any Backup NVRAM shadow range above. See docs/INCIDENT_ROUTE_A_BC0015.md.
 */

/* =========================================================================
 * 3b. Cetus (CXD90058) Reverse-Engineered Sensor, PDAF, DMM & Stage-1/2
 *     Pipeline ABI (FW 4.00, Cortex-R7 Thumb-2, Plan B Phase 2 RE Record)
 * =========================================================================
 *
 * Verified Thumb-2 function entry VAs (all checked for real push prologues in
 * cpapp-b.bin; mid-function call/patch sites are explicitly tagged _SITE_VA /
 * _HOOK_VA rather than _FN_VA):
 *
 *  A. Sensor ImagerDrvParam & SLVS-EC / Camcore Setup
 *   - void cpapp_imager_build_drvparam(void *ctx);              @ 0x0095EA44
 *       Sole constructor binding all 14 ImagerDrvParam tables (37 drive modes).
 *       Reads Table L RdLines @ 0x0095EF92 for shutter SHS ceiling & VMAX check.
 *       Dynamic WINWV_ST write exists ONLY for magnify mode 0x8000 @ 0x0095F2E0.
 *   - int  cpapp_calc_drvparam_with_arg(void *out, u32 mode);   @ 0x00130FC8
 *   - int  cpapp_camcore_drvparam(void *out, const void *i0);   @ 0x00131110
 *       Propagates Table I0 (0x00EA46C6) ActiveH (+26) into Camcore VC0 window.
 *   - int  cpapp_ec_drvparam(void *out, const void *drv);       @ 0x00131290
 *       SLVS-EC 8-lane link/bit-depth/width setup (ZERO dependency on ActiveH).
 *   - int  cpapp_lc_drvparam(void *out, const void *i0);        @ 0x001314C0
 *       Line-controller vertical window setup driven directly from Table I0.
 *   - int  cpapp_zpd_ctrl(void *ctx, ...);                      @ 0x0025BE7C
 *       VC1 ZAF on-sensor PDAF stream controller (site 0x0025BF80; idle when
 *       Reg 0x0005=0x01, 0x000E=0, 0x0010=0 -> Table I1 0x00EA4C44 unchanged).
 *
 *  B. Dual-Engine 60-Physical-Row (30-Binned-Row) Blue-Masked PDAF Correction
 *     & Companion Static DPC / Optical Center Origin Tables
 *     Universal 2x2 coordinate laws (verified across C10 ST=1093, C11 ST=569,
 *     and live hardware planb_p2_pdaf ST=73 -> 0 yellow stripes):
 *       y_pdaf = (WINWV_ST - 69) / 2   (DDX 0x00D58498/A4 & ScTable +0x95E)
 *       crop_y = (WINWV_ST - 73) / 2   (DEFDET 0x00DB3940/54)
 *       opt_y  =  WINWV_ST + 5         (Table E 0x00EA530C/18)
 *   - 0x00D2FCA8 / 0x00D2FE38 / 0x00D2FFC8: Three 400 B (3,200-binned-row)
 *       full-sensor 2x2 Blue-masked PDAF row-shielding bitmaps (DFT k=89 over
 *       2672 rows = 30.0225 binned / 60.045 physical rows, aperiodic -> indexed
 *       by absolute y_pdaf rather than a small modulo phase).
 *   - void cpapp_ddx_pdaf_write_mmio(void *ddx, ...);           @ 0x0025DEF4
 *       Engine A: writes DDX0/1 periodic PDAF gain/offset MMIO +0x54AC (site
 *       0x0025E13C) fed from 0x00D5840C lookup (site 0x0075BAB8).
 *   - void cpapp_zit_pdaf_bitmap_a(void *ctx, ...);             @ 0x0089BF16
 *   - void cpapp_zit_pdaf_bitmap_b(void *ctx, ...);             @ 0x0089BFC8
 *       Engine B: ZIT/SA 3,200-row PDAF bitmap & pixel-replacement engine
 *       (sites 0x0089BF2C / 0x0089C0AE), indexing bitmaps via ScTable +0x95E.
 *   - void cpapp_defdet_boot_preclip(void *ctx);                @ 0x0089F574
 *       Boot-time DEFDET.BIN static defect pre-clipper using 0x00DB3770 crop_y.
 *   - void cpapp_defdet_runtime_crop(void *ctx, ...);           @ 0x0089C886
 *       Runtime static DPC crop matcher using 0x00DB3770 crop_y.
 *
 *  C. DMM L1 RAW / NRV 3DNR Dynamic Allocation & L1/L2 SplitEE Pipeline
 *   - void *cpapp_dmm_get_write_buf(void *dmm, u32 size);       @ 0x0049C7FC
 *       Checks [slot+8] == m_size (site 0x0049C870); reallocates contiguous
 *       DRAM on any m_size change (0x0049CB04 -> 0x004EACD8, no fixed wrap).
 *   - void *cpapp_dmm_alloc_pages(u32 tag, u32 bytes);          @ 0x00AF54E8
 *       Allocates from Cetus's 112 MiB DMM pool (0x01091540: 0x1000 x 28 KiB).
 *   - int  cpapp_param_set_l1(void *ctx, ...);                  @ 0x004C3ECC
 *   - int  cpapp_alloc_nrv_ref(void *ctx, ...);                 @ 0x004C4F5C
 *   - u32  cpapp_nrv_size_query(const void *sc_tbl);            @ 0x007410DC
 *       Dynamically sizes L1 NRV 3DNR ref buffer from ScTable +0x128..+0x13E
 *       (0880 3188 rows = 23.87 MB, 11.35 MB below stock APS-C 0881 35.22 MB).
 *   - int  cpapp_splitee_set_param_l1(void *ee, ...);           @ 0x00749076
 *       Programs L1 IIF/DDX/NRV exclusively from ScTable +0x000..0x172.
 *
 *  D. Dynamic 16:9 Center-Crop & Stage-1 CamLrcSgc Scaler Path (h3168 RE)
 *   - void cpapp_sync_rc_calc2(void *ctx, ...);                 @ 0x004B5CAC
 *       Reads [sl,#0x84] (ImageParam.aspect: 0=16:9, 2=3:2) @ 0x004B605A &
 *       0x004B60E6. When aspect==0 and ActiveH=3168 (> 9*4752/16 = 2673),
 *       udiv @ 0x004B620E shrinks crop_h to 2673 and CalcRCS @ 0x00B074A0
 *       centers crop_y = 247.5 (y_buf in [247.5..2920.5)).
 *       At 0x004B63D6..0x004B63DA (`cmp r0,#3; beq.w 0x4b682c`), Movie mode
 *       takes the cropped path; patching 0x004B63D8 -> `b.n 0x4b63e8; nop`
 *       enters Sony's built-in full-sensor (0, 0, ActiveW, ActiveH) ->
 *       (3840, 2160) path (bypassing both 16:9 crop and IBIS margin crop).
 *   - void cpapp_calc_rcs(void *rcs_out, ...);                  @ 0x00B074A0
 *   - int  cpapp_param_set_l2(void *ctx, ...);                  @ 0x004C44C4
 *       Compares [CamHead+0xD86] (crop_h) vs [CamHead+0x48A] (ActiveH) @
 *       0x004C45D4; if unequal, sets [sp+0x44]=1 -> Split_Ezoom2 instead of
 *       static Split_L1b.
 *   - int  cpapp_split_l1b(void *ee, ...);                      @ 0x00749992
 *       Static ScTable Stage-1 path (sets [ExlWrapper+0]=0 -> uses ScTable
 *       +0x784 V_st and +0x78C V_ph directly).
 *   - int  cpapp_split_ezoom2(void *ee, ...);                   @ 0x0025758C
 *       Dynamic crop/zoom Stage-1 path (sets [ExlWrapper+0]=2, DRAM y_off
 *       stride adjust @ 0x00257BD4, calls calcSgcParamCamEzoom2E).
 *   - int  cpapp_calc_sgc_ezoom2e(void *exl, ...);              @ 0x0076D202
 *       Computes independent dynamic X/Y CamLrcSgc steps into ExlWrapper+0x690.
 *   - void cpapp_write_cam_lrc_sgc(void *exl, ...);             @ 0x0025DBB8
 *       Writes CamLrcSgc MMIO +0x9000..0x905C from ExlWrapper+0x690 when
 *       mode in {1,2}, or from static ScTable +0x784/+0x78C when mode==0.
 */
#define CPAPP_FN_IMAGER_BUILD_DRV_VA    0x0095EA44u
#define CPAPP_FN_CALC_DRVPARAM_ARG_VA   0x00130FC8u
#define CPAPP_FN_CAMCORE_DRVPARAM_VA    0x00131110u
#define CPAPP_FN_EC_DRVPARAM_VA         0x00131290u
#define CPAPP_FN_LC_DRVPARAM_VA         0x001314C0u
#define CPAPP_FN_ZPD_CTRL_VA            0x0025BE7Cu

#define CPAPP_PDAF_BITMAP0_VA           0x00D2FCA8u /* 400 B (3,200-row 2x2 bitmap 0) */
#define CPAPP_PDAF_BITMAP1_VA           0x00D2FE38u /* 400 B (3,200-row 2x2 bitmap 1) */
#define CPAPP_PDAF_BITMAP2_VA           0x00D2FFC8u /* 400 B (3,200-row 2x2 bitmap 2) */
#define CPAPP_SITE_DDX_PDAF_LOOKUP_VA   0x0075BAB8u
#define CPAPP_FN_DDX_PDAF_WRITE_MMIO_VA 0x0025DEF4u /* MMIO +0x54AC write @ 0x0025E13C */
#define CPAPP_FN_ZIT_PDAF_BITMAP_A_VA   0x0089BF16u /* ScTable +0x95E reader A */
#define CPAPP_FN_ZIT_PDAF_BITMAP_B_VA   0x0089BFC8u /* ScTable +0x95E reader B */
#define CPAPP_FN_DEFDET_BOOT_PRECLIP_VA 0x0089F574u
#define CPAPP_FN_DEFDET_RUNTIME_CROP_VA 0x0089C886u

#define CPAPP_DMM_POOL_DESC_VA          0x01091540u /* 112 MiB Cetus DMM page pool */
#define CPAPP_FN_DMM_GET_WRITE_BUF_VA   0x0049C7FCu
#define CPAPP_FN_DMM_ALLOC_PAGES_VA     0x00AF54E8u
#define CPAPP_FN_PARAM_SET_L1_VA        0x004C3ECCu
#define CPAPP_FN_PARAM_SET_L2_VA        0x004C44C4u
#define CPAPP_FN_ALLOC_NRV_REF_VA       0x004C4F5Cu
#define CPAPP_FN_NRV_SIZE_QUERY_VA      0x007410DCu
#define CPAPP_FN_SPLITEE_SET_L1_VA      0x00749076u

#define CPAPP_FN_SYNCRC_CALC2_VA        0x004B5CACu
#define CPAPP_FN_CALC_RCS_VA            0x00B074A0u
#define CPAPP_FN_SPLIT_L1B_VA           0x00749992u
#define CPAPP_FN_SPLIT_EZOOM2_VA        0x0025758Cu /* DRAM y_off stride @ 0x00257BD4 */
#define CPAPP_FN_CALC_SGC_EZOOM2E_VA    0x0076D202u
#define CPAPP_FN_WRITE_CAM_LRC_SGC_VA   0x0025DBB8u

/* 1-word full-sensor diagnostic squash hook inside cpapp_sync_rc_calc2 (Option A-1):
 * Replaces `cmp r0,#3; beq.w 0x4b682c` (lo16) with `b.n 0x4b63e8; nop` so Movie
 * mode uses full (0, 0, ActiveW, ActiveH) -> (3840, 2160) without 16:9/IBIS crop. */
#define CPAPP_HOOK_SYNCRC_FULLSENSOR_VA  0x004B63D8u
#define CPAPP_HOOK_SYNCRC_FULLSENSOR_OFF (CPAPP_HOOK_SYNCRC_FULLSENSOR_VA - CPAPP_LOAD_VA)
#define CPAPP_HOOK_SYNCRC_FULLSENSOR_ORIG 0xF0002803u
#define CPAPP_HOOK_SYNCRC_FULLSENSOR_NEW  0xBF00E006u

/* Optional 4-word IBIS-compatible 3:2 aspect override in cpapp_sync_rc_calc2 (Option A-2) */
#define CPAPP_HOOK_SYNCRC_ASP_A0_VA     0x004B6058u /* 0xF8DA5594u -> 0x23025594u */
#define CPAPP_HOOK_SYNCRC_ASP_A1_VA     0x004B605Cu /* 0xF2C03084u -> 0xF2C0BF00u */
#define CPAPP_HOOK_SYNCRC_ASP_B0_VA     0x004B60E4u /* 0xF8DA8114u -> 0x20028114u */
#define CPAPP_HOOK_SYNCRC_ASP_B1_VA     0x004B60E8u /* 0x28040084u -> 0x2804BF00u */

_Static_assert(CPAPP_HOOK_SYNCRC_FULLSENSOR_VA < 0x0119E040u,
               "Full-sensor SyncRC hook must stay strictly below Backup shadow");

/*
 * Plan B Phase 2c: Cetus SyncRC Stage-1/Stage-2 Crop & CamLrcDst (LDC) Mesh Pipeline
 * Base load VA of cpapp-b.bin: 0x00108000 (file_off = VA - 0x00108000).
 * All *_VA macros below are verified function entry VAs (Thumb bit 0 NOT set).
 * Mid-function instruction patch targets use *_SITE_VA.
 */
#define CPAPP_IMAGER_BUILD_DRV_PARAM_VA         0x00131618u /* push {r4-r7, lr} */
#define CPAPP_RCT_NORMALIZE_DIST_PARAM_VA       0x0013D838u /* push {r4-r7, lr} */
#define CPAPP_LDC_EVAL_GRID_MESH_VA             0x003F8E60u /* push {r4-r7, lr} */
#define CPAPP_LDC_EVAL_MESH_VERTICES_VA         0x003F947Cu /* push {r4-r7, lr} */
#define CPAPP_SYNC_RC_APPLY_IMAGE_PARAM_VA      0x004B0C68u /* push {r4-r7, lr} */
#define CPAPP_MOVIE_VD_CROP_RUNNER_VA           0x004B232Cu /* push {r4-r7, lr} */
#define CPAPP_SYNC_RC_LOAD_SC_GEOM_VA           0x004B5830u /* push {r4-r7, lr} */
#define CPAPP_SYNC_RC_CALC2_VA                  0x004B5CACu /* push {r4-r7, lr} */
#define CPAPP_MOVIE_VD_EZOOM_CALC_VA            0x004B7A04u /* push {r4-r7, lr} */
#define CPAPP_MOVIE_L2_PARAM_DISPATCH_VA        0x004C67ACu /* push {r4-r7, lr} */
#define CPAPP_MOVIE_PACK_L2_DST_PARAM_VA        0x004C6D6Cu /* push {r4-r7, lr} */
#define CPAPP_EZOOM2_CALC_STEP_VA               0x004DC5C0u /* push {r4, r5, r7, lr} */
#define CPAPP_EZOOM2_SOLVE_RECT_VA              0x004DDFD4u /* push {r4-r7, lr} */
#define CPAPP_LDC_INIT_SYNC_CFG_VA              0x004E7A70u /* push {r4-r7, lr} */
#define CPAPP_LDC_INIT_STILL_CFG_VA             0x004E8250u /* push {r4-r7, lr} */
#define CPAPP_CAMLRC_NORMALIZE_DIST_PARAM_VA    0x0051A3C8u /* push {r4-r7, lr} */
#define CPAPP_LDC_LOAD_OPT_CENTER_STATE_VA      0x00A6FC94u /* push {r4, r5, r7, lr} */
#define CPAPP_LDC_SETUP_GRID_PITCH_VA           0x00A70256u /* push {r4-r7, lr} */
#define CPAPP_LDC_BUILD_MESH_SYNC_VA            0x00A8E3F4u /* push {r4-r7, lr} */
#define CPAPP_CALC_RCS_VA                       0x00B074A0u /* push {r4-r7, lr} */
#define CPAPP_CALC_RCS_WRAP_VA                  0x00B07A26u /* push {r4-r7, lr} */
#define CPAPP_MAKE_DIST_PARAM_FOR_SYNC_VA       0x00B08B1Au /* push {r4-r7, lr} */
#define CPAPP_LDC_CALC_FULL_SENSOR_SIZE_VA      0x00B0A04Au /* push {r4-r7, lr} */
#define CPAPP_LDC_COPY_DRV_OPT_CENTER_VA        0x00B0A0A4u /* leaf: ldr r2, [r0, #0x30] .. bx lr */
#define CPAPP_IPC_RECV_PARAMSET_VA              0x00B0CD58u /* push {r4-r7, lr} */

/* Mid-function 4-byte-aligned .text patch sites for Plan B Phase 2c (4752x3168 pure-Cetus probe) */
#define CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_VA  0x004B6398u /* inside cpapp_sync_rc_calc2: lsls r0,r0,#29; bpl.n -> nop */
#define CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_OFF (CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_VA - CPAPP_LOAD_VA)
#define CPAPP_SYNC_RC_RECT2_FULL_BYPASS_ORIG     0xD5190740u
#define CPAPP_SYNC_RC_RECT2_FULL_BYPASS_NEW      0xBF000740u

#define CPAPP_SYNC_RC_RECT1_FULL_BYPASS_SITE_VA  CPAPP_HOOK_SYNCRC_FULLSENSOR_VA /* 0x004B63D8u */

#define CPAPP_LDC_SYNC_Y0_LOAD_SITE_VA           0x004E7DB4u /* inside cpapp_ldc_init_sync_cfg: ldrh.w r0,[sl,#2] -> mov.w r0,#0 */
#define CPAPP_LDC_SYNC_Y0_LOAD_SITE_OFF          (CPAPP_LDC_SYNC_Y0_LOAD_SITE_VA - CPAPP_LOAD_VA)
#define CPAPP_LDC_SYNC_Y0_LOAD_ORIG              0x0002F8BAu
#define CPAPP_LDC_SYNC_Y0_LOAD_NEW               0x0000F04Fu

#define CPAPP_LDC_SYNC_H_LOAD_SITE_VA            0x004E7DC4u /* inside cpapp_ldc_init_sync_cfg: ldrh.w r0,[sl,#6] -> mov.w r0,#3168 */
#define CPAPP_LDC_SYNC_H_LOAD_SITE_OFF           (CPAPP_LDC_SYNC_H_LOAD_SITE_VA - CPAPP_LOAD_VA)
#define CPAPP_LDC_SYNC_H_LOAD_ORIG               0x0006F8BAu
#define CPAPP_LDC_SYNC_H_LOAD_NEW_3168           0x6046F44Fu

_Static_assert((CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_VA & 3u) == 0u &&
               CPAPP_SYNC_RC_RECT2_FULL_BYPASS_SITE_VA < 0x0119E040u,
               "Rect2 full-bypass site must be 4-byte aligned and below Backup shadow");
_Static_assert((CPAPP_LDC_SYNC_Y0_LOAD_SITE_VA & 3u) == 0u &&
               CPAPP_LDC_SYNC_Y0_LOAD_SITE_VA < 0x0119E040u,
               "LDC sync y0 site must be 4-byte aligned and below Backup shadow");
_Static_assert((CPAPP_LDC_SYNC_H_LOAD_SITE_VA & 3u) == 0u &&
               CPAPP_LDC_SYNC_H_LOAD_SITE_VA < 0x0119E040u,
               "LDC sync h site must be 4-byte aligned and below Backup shadow");

#ifndef __ASSEMBLER__
/* Populate 352-byte ImagerDrvParam descriptor from Cetus per-mode tables (0x00131618). */
void cpapp_imager_build_drv_param(void *drv_param_out, uint32_t drive_mode_idx);
/* Scale CamLrcDst 10-tile mesh pitch (+0x16/+0x18) & valid span (+0x1C/+0x1E) by stage1_dim / rect1_dim (0x0013D838). */
void cpapp_rct_normalize_dist_param(void *dist_param, uint16_t stage1_dim, uint16_t rect1_dim, uint32_t axis_is_x);
/* Evaluate 11x11 lens distortion correction mesh & grid pitch into ldc_out (0x003F8E60). */
uint32_t cpapp_ldc_eval_grid_mesh(void *mesh_ctx, const void *ldc_cfg, void *grid_work, void *ldc_out, void *ext_arg);
/* Evaluate per-vertex radial distortion warp offsets across the 11x11 LDC grid (0x003F947C). */
void cpapp_ldc_eval_mesh_vertices(uint32_t mode, const void *ldc_cfg, void *grid_work, void *out_state);
/* Unpack SyncRCOut Q12 Rect1/Rect2 crops & LDC params into runtime ImageParam struct (0x004B0C68). */
void cpapp_sync_rc_apply_image_param(void *wf_ctx, const void *sync_rc_out, void *image_param_out);
/* Per-VD Movie crop/zoom runner that updates Stage-1/Stage-2 scaler & LDC hardware packets (0x004B232C). */
void cpapp_movie_vd_crop_runner(void *movie_vd_ctx);
/* Load sensor/Stage-1/Stage-2 base dimensions from active ScTable into WFParamBase +0xB3C..+0xB52 (0x004B5830). */
void cpapp_sync_rc_load_sc_geom(void *wf_param_base, const void *sc_table);
/* Master Movie/LiveView SyncRC geometry solver: builds LDC mesh, Rect1 (Stage-1), and Rect2 (Stage-2) (0x004B5CAC). */
void cpapp_sync_rc_calc2(void *wf_param_base, const uint32_t *mode_flags, void *sync_rc_out);
/* Per-VD Movie ezoom/Stage-2 crop calculator reading ImageParam +0x10C0..+0x10DE (0x004B7A04). */
void cpapp_movie_vd_ezoom_calc(void *ezoom_ctx, const void *image_param, void *l2_out);
/* Dispatch computed Movie Stage-2 scaler & distortion parameters to L2 ISP packet builder (0x004C67AC). */
void cpapp_movie_l2_param_dispatch(void *l2_ctx, const void *ezoom_out);
/* Pack Stage-2 CamLrcSgc independent X/Y scaler steps & crop offsets into hardware descriptor (0x004C6D6C). */
void cpapp_movie_pack_l2_dst_param(void *hw_l2_pkt, const void *l2_param);
/* Compute Q14 CamLrcSgc scaler step & phase for a single axis (in_dim -> out_dim, max 4.0x) (0x004DC5C0). */
int32_t cpapp_ezoom2_calc_step(uint32_t in_q4, uint32_t out_px, void *step_out);
/* Solve Stage-2 (CamLrcSgc) X and Y scaler steps from Stage-1 Rect2 crop to final output WxH (0x004DDFD4). */
int32_t cpapp_ezoom2_solve_rect(const void *rect2_in, const uint16_t *out_wh, void *ezoom2_out);
/* Initialize 120-byte ldc_cfg (+0x64..+0x6A = x0, y0, w, h; +0x39 = 1) for Movie/LV Sync LDC (0x004E7A70). */
int32_t cpapp_ldc_init_sync_cfg(const void *imager_drv_handle, const void *sync_ldc_in, void *ldc_cfg_out);
/* Initialize 120-byte ldc_cfg (+0x64..+0x6A; +0x39 = 0) for Still-capture LDC (0x004E8250). */
int32_t cpapp_ldc_init_still_cfg(const void *imager_drv_handle, const void *still_ldc_in, void *ldc_cfg_out);
/* Inner CamLrc implementation normalizing distortion grid pitch & reciprocal to post-Stage-1 coords (0x0051A3C8). */
void cpapp_camlrc_normalize_dist_param(void *dist_param, uint16_t stage1_dim, uint16_t rect1_dim, uint32_t axis_is_x);
/* Populate active optical-center & lens state work struct prior to LDC vertex evaluation (0x00A6FC94). */
void cpapp_ldc_load_opt_center_state(const void *ldc_cfg, void *opt_work_out);
/* Compute 10-tile LDC grid pitch (dim << 3) & reciprocal (0x2000000 / dim) from ldc_cfg +0x68/+0x6A (0x00A70256). */
void cpapp_ldc_setup_grid_pitch(const void *ldc_cfg, void *grid_work, void *pitch_out, uint32_t flags);
/* Top-level Sync LDC mesh builder invoking cpapp_ldc_eval_grid_mesh (0x00A8E3F4). */
int32_t cpapp_ldc_build_mesh_sync(const void *ldc_cfg, void *opt_info, void *dist_out, void *work_buf);
/* Core CalcRCS solver computing Stage-1 Rect1 and Stage-2 Rect2 crops for target aspect & zoom (0x00B074A0). */
int32_t cpapp_calc_rcs(const void *rcs_in, void *sync_rc_out);
/* Wrapper around cpapp_calc_rcs used by cpapp_sync_rc_calc2 (0x00B07A26). */
int32_t cpapp_calc_rcs_wrap(const void *rcs_in, void *sync_rc_out);
/* Build Movie/LiveView Sync lens distortion mesh & grid parameters into SyncRCOut +0x08..+0x38 (0x00B08B1A). */
int32_t cpapp_make_dist_param_for_sync(const void *imager_drv_handle, const void *sync_ldc_in, void *dist_en, void *dist_out);
/* Compute binned full-sensor dimensions into ldc_cfg +0x60/+0x62 from DrvParam +0x54/+0x66 (0x00B0A04A). */
void cpapp_ldc_calc_full_sensor_size(const void *drv_param_flat, uint16_t fb_w, uint16_t fb_h, void *ldc_cfg_out);
/* Copy sensor pitch & Table E optical-center offsets (+12/+14) from ImagerDrv handle into ldc_cfg +0x14..+0x20 (0x00B0A0A4). */
int32_t cpapp_ldc_copy_drv_opt_center(const void *imager_drv_handle, void *ldc_cfg_out);
/* Receive Mira IPC ID 21 ParamSet payload into Cetus shadow ParamSet (0x0164FD80 / 0x01650420) (0x00B0CD58). */
void cpapp_ipc_recv_paramset(const void *ipc_msg, uint32_t msg_len);
#endif /* !__ASSEMBLER__ */

/* =========================================================================
 * 4. Mira RTOS av-cam.bin (FW 4.00, AArch64, loaded at DRAM 0x401000000)
 * ========================================================================= */
#define AVCAM_DRAM_BASE                 0x401000000ull
#define AVCAM_CC_BASE                   0x38CF54u   /* CreateCh table */
#define AVCAM_CC_STRIDE                 0x90u
#define AVCAM_CC_OFF_W                  0x7Eu       /* u16 output width */
#define AVCAM_CC_OFF_H                  0x80u       /* u16 output height */

#define AVCAM_ES_BASE                   0x3A53E4u   /* EncSetting table */
#define AVCAM_ES_STRIDE                 0x100u
#define AVCAM_ES_OFF_W                  0x04u       /* u16 encode width */
#define AVCAM_ES_OFF_H                  0x06u       /* u16 encode height */
#define AVCAM_ES_OFF_SRC_W              0x34u       /* u32 ISP source width */
#define AVCAM_ES_OFF_SRC_H              0x38u       /* u32 ISP source height */
#define AVCAM_ES_OFF_BW                 0x4Cu       /* u32 YUV buffer width (1.5x W) */
#define AVCAM_ES_OFF_VC0                0x56u       /* u16 VC0 vertical crop/lines */
#define AVCAM_ES_OFF_HEVC_SPS_WH        0x8Au       /* u16[2] HEVC SPS W/H */
#define AVCAM_ES_OFF_AVC_SPS_WH         0x8Eu       /* u16[2] AVC SPS W/H */

/* Key av-cam.bin function & table offsets from AVCAM_DRAM_BASE */
#define AVCAM_OFF_PIN_ASPECT_MAP        0x163B7Cu   /* Pin.aspect -> 0xFF (ignored by REC) */
#define AVCAM_OFF_DFS_TIER1             0x16A4B0u
#define AVCAM_OFF_DFS_TIER2             0x178FE0u
#define AVCAM_OFF_IMOLA_QUEUE           0x1A2D5Cu
#define AVCAM_OFF_CREATE_CH_LOOKUP      0x22311Cu
#define AVCAM_OFF_IMOLA_YCPIN_CHECK     0x249C1Cu
#define AVCAM_OFF_AVC_SEI_STUFF         0x279A20u
#define AVCAM_OFF_AVC_SIZE_TABLE        0x353F50u
#define AVCAM_AVC_SIZE_TBL1_OFF         0x353FD0u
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
