// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 The PureDarwin Project
//! The few pieces of Linux's `kernel` crate that Gravity's fw/ and hw/ refer to.
#![allow(non_camel_case_types, non_snake_case, non_upper_case_globals)]

pub(crate) mod sizes {
    pub(crate) const SZ_16K: usize = 0x4000;
    pub(crate) const SZ_64K: usize = 0x1_0000;
    pub(crate) const SZ_16M: usize = 0x100_0000;
}

pub(crate) mod io {
    pub(crate) trait Io {}
    pub(crate) use crate::register;

    /// Where a register is, and what type its value has.
    pub(crate) trait Register: Copy {
        type Raw: Copy;
        const OFFSET: usize;
        fn from_u64(value: u64) -> Self;
    }
    pub(crate) struct Location<R>(pub(crate) core::marker::PhantomData<R>);
    #[derive(Copy, Clone)]
    pub(crate) struct Field<T>(pub(crate) T);
    impl<T: Copy> Field<T> {
        pub(crate) fn get(self) -> T {
            self.0
        }
    }
}

/// Linux's `register!`, reading only: a value type and, under the same name, its location.
#[macro_export]
macro_rules! register {
    ($( $(#[$m:meta])* $v:vis $name:ident($raw:ty) @ $offset:literal {
        $( $(#[$fm:meta])* $hi:literal : $lo:literal $field:ident $(=> $kind:ty)?; )*
    } )*) => { $(
        $(#[$m])*
        #[allow(non_camel_case_types)]
        #[derive(Copy, Clone)]
        $v struct $name { raw: $raw }
        #[allow(non_upper_case_globals)]
        $v const $name: $crate::linux::io::Location<$name> =
            $crate::linux::io::Location(core::marker::PhantomData);
        #[allow(dead_code)]
        impl $name {
            $v fn from_raw(raw: $raw) -> Self { Self { raw } }
            $v fn into_raw(self) -> $raw { self.raw }
            $( $v fn $field(self) -> $crate::linux::io::Field<$raw> {
                $crate::linux::io::Field((self.raw >> $lo) & (<$raw>::MAX >> (<$raw>::BITS - 1 - ($hi - $lo))))
            } )*
        }
        impl $crate::linux::io::Register for $name {
            type Raw = $raw;
            const OFFSET: usize = $offset;
            fn from_u64(value: u64) -> Self { Self { raw: value as $raw } }
        }
    )* };
}

/// The render and compute commands of include/uapi/drm/asahi_drm.h. test_start.cpp checks them by
/// filling in Mesa's own.
pub(crate) mod uapi {
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_helper_program { pub(crate) binary: u32, pub(crate) cfg: u32, pub(crate) data: u64 }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_bg_eot { pub(crate) usc: u32, pub(crate) rsrc_spec: u32 }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_zls_buffer {
        pub(crate) base: u64, pub(crate) comp_base: u64, pub(crate) stride: u32, pub(crate) comp_stride: u32,
    }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_attachment { pub(crate) pointer: u64, pub(crate) size: u64, pub(crate) pad: u32, pub(crate) flags: u32 }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_timestamp { pub(crate) handle: u32, pub(crate) offset: u32 }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_timestamps { pub(crate) start: drm_asahi_timestamp, pub(crate) end: drm_asahi_timestamp }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_cmd_render {
        pub(crate) flags: u32, pub(crate) isp_zls_pixels: u32,
        pub(crate) vdm_ctrl_stream_base: u64,
        pub(crate) vertex_helper: drm_asahi_helper_program, pub(crate) fragment_helper: drm_asahi_helper_program,
        pub(crate) isp_scissor_base: u64, pub(crate) isp_dbias_base: u64, pub(crate) isp_oclqry_base: u64,
        pub(crate) depth: drm_asahi_zls_buffer, pub(crate) stencil: drm_asahi_zls_buffer,
        pub(crate) zls_ctrl: u64, pub(crate) ppp_multisamplectl: u64, pub(crate) sampler_heap: u64,
        pub(crate) ppp_ctrl: u32, pub(crate) width_px: u16, pub(crate) height_px: u16, pub(crate) layers: u16,
        pub(crate) sampler_count: u16, pub(crate) utile_width_px: u8, pub(crate) utile_height_px: u8,
        pub(crate) samples: u8, pub(crate) sample_size_B: u8,
        pub(crate) isp_merge_upper_x: u32, pub(crate) isp_merge_upper_y: u32,
        pub(crate) bg: drm_asahi_bg_eot, pub(crate) eot: drm_asahi_bg_eot,
        pub(crate) partial_bg: drm_asahi_bg_eot, pub(crate) partial_eot: drm_asahi_bg_eot,
        pub(crate) isp_bgobjdepth: u32, pub(crate) isp_bgobjvals: u32,
        pub(crate) ts_vtx: drm_asahi_timestamps, pub(crate) ts_frag: drm_asahi_timestamps,
    }
    #[repr(C)]
    #[derive(Copy, Clone, Default)]
    pub(crate) struct drm_asahi_cmd_compute {
        pub(crate) flags: u32, pub(crate) sampler_count: u32,
        pub(crate) cdm_ctrl_stream_base: u64, pub(crate) cdm_ctrl_stream_end: u64, pub(crate) sampler_heap: u64,
        pub(crate) helper: drm_asahi_helper_program, pub(crate) ts: drm_asahi_timestamps,
    }
    pub(crate) const drm_asahi_render_flags_DRM_ASAHI_RENDER_VERTEX_SCRATCH: u32 = 1 << 0;
    pub(crate) const drm_asahi_render_flags_DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES: u32 = 1 << 1;
    pub(crate) const drm_asahi_render_flags_DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING: u32 = 1 << 2;
    pub(crate) const drm_asahi_render_flags_DRM_ASAHI_RENDER_FEW_PRIMITIVES: u32 = 1 << 30;
    pub(crate) const drm_asahi_render_flags_DRM_ASAHI_RENDER_DBIAS_IS_INT: u32 = 1 << 18;
}
