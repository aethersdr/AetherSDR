# nec2++ in AetherSDR

- **Upstream:** https://github.com/tmolteno/necpp
- **Version:** 2.3.6, commit `cf463d8d5f409499d09a6b1a5d14d09c5ee79a53`
- **License:** GPL-2.0-or-later (`COPYING`)
- **Eigen:** 5.0.1, https://gitlab.com/libeigen/eigen, MPL-2.0
  (`eigen/COPYING.MPL2`). Only the headers nec2++ includes, unchanged.
  `BFloat16.h` is Apache-2.0 (`eigen/COPYING.APACHE`). `Half.h`, `MKL_support.h`
  and `AlignedBox.h` contain code under BSD terms (`eigen/COPYING.BSD`).

It is called from `src/core/terrain/TerrainWireSolver.cpp` and nowhere else. It
keeps some of its working values in static storage, so that file lets one solve
run at a time.

## Left out

The command-line programs, the file readers that only they use, the Python and
Ruby bindings, the examples and the tests.

## Changes

1. `src/config.h` is written by hand. Upstream generates it.
2. `src/safe_array.h`: Eigen's `eigen_assert` throws `std::out_of_range`, in every
   build. Otherwise a model with a bad segment number would end the program, or
   read outside its memory in a release build.
3. `src/c_geometry.{h,cpp}`, `check_junctions()`: a junction whose segments do not
   lead back to each other throws a `nec_exception`. A wire whose end almost
   touches a closed loop made the walks in `resolve_junctions()` and `trio()` go
   around forever, and take more and more memory.

The build defines `EIGEN_DONT_VECTORIZE`, so every CPU gives the same numbers.

## When refreshing

Check whether upstream has the last two changes by now, and drop those it has.
