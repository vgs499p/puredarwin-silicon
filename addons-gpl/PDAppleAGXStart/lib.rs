// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 The PureDarwin Project
#![cfg_attr(not(test), no_std)]
#![allow(dead_code, unused_imports, unfulfilled_lint_expectations)]

extern crate self as kernel;

#[macro_use]
mod linux;
pub(crate) use linux::{io, sizes, uapi};
mod dt;
#[path = "gravity/fw/mod.rs"]
#[macro_use]
mod fw;
#[path = "gravity/hw/mod.rs"]
mod hw;
mod start;
mod queue;
mod render;

mod channel {
    /// Where a channel's cursors and ring are, from Gravity's channel.rs.
    #[derive(Copy, Clone, Debug, Default, Eq, PartialEq)]
    pub(crate) struct ChannelDesc {
        pub(crate) states: [u64; 3],
        pub(crate) ring: u64,
    }
}

/// The GPU's registers, for the code that reads them.
mod driver {
    use crate::linux::io::{Location, Register};

    pub(crate) struct SgxIoMem<'a> {
        pub(crate) read: &'a dyn Fn(usize) -> u32,
    }
    impl SgxIoMem<'_> {
        pub(crate) fn try_read32(&self, offset: usize) -> Result<u32, ()> {
            Ok((self.read)(offset))
        }
        pub(crate) fn try_read<R: Register>(&self, _: Location<R>) -> Result<R, ()> {
            Ok(R::from_u64(u64::from((self.read)(R::OFFSET))))
        }
    }
}

#[cfg(not(test))]
#[panic_handler]
fn panic(_: &core::panic::PanicInfo<'_>) -> ! {
    loop {}
}
