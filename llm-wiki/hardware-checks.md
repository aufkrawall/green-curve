# Hardware checks

Summary: what the simulations assume and only a real card can confirm. Run by hand, on a
card and driver of your own, before a release that touches the write path. Nothing here
runs automatically, and no test in this repository writes to a physical GPU.

Source anchors: `tests/sim_virtual_world.h`, `tests/sim_gpu_profiles.h`,
`tests/sim_quirk_matrix.h`.

## Before

- Note GPU, driver version, operating system and the settings in use. Reset first, and
  keep the debug log on.
- Start with small values (offset +15 to +30 MHz, memory +50 MHz, power 95 %).

## Checks

| Area | Do | Expect |
| --- | --- | --- |
| Offset route | Uniform offset, then one with low points left out, then 0 | Each point carries only the new offset; the log names no leftover |
| Negative offset and own points | Offset -45, some points +60, then Reset under load | No clock above both settings in a fast external clock reading |
| Locks | Flatten, then hard lock, then change memory twice | The hard lock stays |
| Warm and cold curve | Flatten that just fits a warm card, suspend for a long time, wake | Restored, or refused with the reason; the fan curve keeps running |
| Fixed and curve fan | Change by 1 %, load on and off, zero RPM on and off | The fan follows; the shown temperature moves |
| Wake-up | Suspend twice in a row; suspend during an Apply | Settings are back once, or named as missing |
| Driver update | Update with settings applied, with and without a restart in between | Refused or restored, never half |
| Two cards | Apply on A, select B, apply, Reset B, back to A | A is untouched; the whole curve of B is editable |
| Accounts | Second user signed in, inside and outside the permitted group | Only permitted users change anything |
| Reset | After each block | Stock clocks, stock power, Auto fan |

## Unverified assumptions of the simulation

- Whether real drivers drop a VF write or report an error for one that took effect.
- Which generations refuse a clock limit, and how an open-ended one is answered.
- How long identity and sensor queries fail after a wake.
- Exact size of the clock step per generation and of the temperature drift.

Last verified: 2026-12-31 (text only; no card was used).
