# SOEM build files for QNX (qnx-ports layout)

These files follow the layout of
[qnx-ports/build-files](https://github.com/qnx-ports/build-files) (`ports/<name>/`)
so the port can be contributed there as `ports/SOEM`.

**NOTE**: like all qnx-ports, building requires a Linux host (or the qnx-ports
Docker image) with QNX SDP 8.0.

```bash
source ~/qnx800/qnxsdp-env.sh
# from the soem-qnx repository root:
scripts/fetch_upstream.sh                      # SOEM @ pinned commit + QNX port
make -C qnx-ports/SOEM install -j4             # builds nto-x86_64-o and nto-aarch64-le
# installs to $QNX_TARGET/<arch>/usr/local/{bin,lib,include}
```

To stage elsewhere: `make -C qnx-ports/SOEM install INSTALL_ROOT_nto=/tmp/staging USE_INSTALL_ROOT=true`.

The `scripts/build_qnx.sh` script in the repository root does the same with
plain CMake and also builds `ecat_rt_demo`.
