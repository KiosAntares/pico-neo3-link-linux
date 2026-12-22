#!/usr/bin/env python3
"""Graft the Pico Neo 3 Link driver into a Monado source tree.

  ./apply-to-monado.py /path/to/monado

Copies the driver and builder, then patches the places Monado needs an in-tree
driver registered. Idempotent: re-running is a no-op.

Monado gates the builder list on T_BUILDER_* defines rather than the
XRT_BUILD_DRIVER_* ones, so both have to be wired up.
"""
import shutil, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
root = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
if root is None or not (root / "src/xrt/drivers").is_dir():
    sys.exit("usage: apply-to-monado.py /path/to/monado (source tree)")

edits = 0


def patch(rel, anchor, addition, note, before=False):
    global edits
    path = root / rel
    text = path.read_text()
    if addition.strip() and addition.strip() in text:
        print(f"  = {rel}: already has {note}")
        return
    if anchor not in text:
        sys.exit(f"  ! {rel}: anchor not found for {note}:\n{anchor!r}")
    i = text.index(anchor)
    i = i if before else i + len(anchor)
    path.write_text(text[:i] + addition + text[i:])
    edits += 1
    print(f"  + {rel}: {note}")


# ---- driver sources -------------------------------------------------------
dst = root / "src/xrt/drivers/pico"
dst.mkdir(exist_ok=True)
for name in ("pico_hmd.c", "pico_interface.h"):
    shutil.copy2(HERE / "pico" / name, dst / name)
shutil.copy2(HERE / "pico/target_builder_pico.c",
             root / "src/xrt/targets/common/target_builder_pico.c")
print("  + src/xrt/drivers/pico/{pico_hmd.c,pico_interface.h}")
print("  + src/xrt/targets/common/target_builder_pico.c")

# ---- build option ---------------------------------------------------------
patch("CMakeLists.txt",
      'option(XRT_BUILD_DRIVER_SIMULATED "Enable simulated driver" ON)',
      '\noption(XRT_BUILD_DRIVER_PICO "Enable Pico Neo 3 Link driver" ON)',
      "build option")

# Must be listed here or it never reaches the generated config header.
patch("CMakeLists.txt", '\n\t"SIMULATED"', '\n\t"PICO"', "AVAILABLE_DRIVERS entry")

patch("CMakeLists.txt",
      'message(STATUS "#    DRIVER_SIMULATED:            ${XRT_BUILD_DRIVER_SIMULATED}")',
      '\nmessage(STATUS "#    DRIVER_PICO:                 ${XRT_BUILD_DRIVER_PICO}")',
      "configure-summary line")

# ---- driver library -------------------------------------------------------
patch("src/xrt/drivers/CMakeLists.txt",
      "if(XRT_BUILD_DRIVER_SIMULATED)",
      """if(XRT_BUILD_DRIVER_PICO)
\tadd_library(drv_pico STATIC pico/pico_hmd.c pico/pico_interface.h)
\ttarget_link_libraries(drv_pico PRIVATE xrt-interfaces aux_util aux_os aux_math)
\tlist(APPEND ENABLED_HEADSET_DRIVERS pico)
endif()

""",
      "drv_pico library",
      before=True)

# ---- builder build wiring -------------------------------------------------
patch("src/xrt/targets/common/CMakeLists.txt",
      "if(XRT_BUILD_DRIVER_SIMULATED)\n\ttarget_sources(target_lists PRIVATE target_builder_simulated.c)\nendif()",
      "\n\nif(XRT_BUILD_DRIVER_PICO)\n\ttarget_sources(target_lists PRIVATE target_builder_pico.c)\nendif()",
      "builder source")

patch("src/xrt/targets/common/CMakeLists.txt",
      "if(XRT_BUILD_DRIVER_SIMULATED)\n\ttarget_link_libraries(target_lists PRIVATE drv_simulated)\nendif()",
      "\n\nif(XRT_BUILD_DRIVER_PICO)\n\ttarget_link_libraries(target_lists PRIVATE drv_pico)\nendif()",
      "builder link")

# ---- builder declaration --------------------------------------------------
patch("src/xrt/targets/common/target_builder_interface.h",
      "#if defined(XRT_BUILD_DRIVER_SIMULATED) || defined(XRT_DOXYGEN)\n#define T_BUILDER_SIMULATED\n#endif",
      "\n\n#if defined(XRT_BUILD_DRIVER_PICO) || defined(XRT_DOXYGEN)\n#define T_BUILDER_PICO\n#endif",
      "T_BUILDER_PICO define")

patch("src/xrt/targets/common/target_builder_interface.h",
      "struct xrt_builder *\nt_builder_simulated_create(void);\n#endif",
      """

#ifdef T_BUILDER_PICO
/*!
 * Builder for @ref drv_pico devices.
 */
struct xrt_builder *
t_builder_pico_create(void);
#endif""",
      "builder declaration")

# ---- builder registration -------------------------------------------------
patch("src/xrt/targets/common/target_lists.c",
      "#endif // T_BUILDER_SIMULATED",
      "\n\n#ifdef T_BUILDER_PICO\n    t_builder_pico_create,\n#endif // T_BUILDER_PICO",
      "builder registration")

# ---- distortion shader ----------------------------------------------------
# The Pico's lens polynomial has no valid mapping for the panel corners -- the
# round Fresnel cannot show them. The driver lets those UVs run outside [0,1];
# without this the sampler clamps and smears the edge texels across the corner.
patch("src/xrt/compositor/shaders/mesh.frag",
      "void main()\n{",
      """
\t// Outside the source texture there is nothing to show. Sampling would
\t// clamp and smear the edge texels, so paint it black instead.
\tvec2 clamped = clamp(in_guv, vec2(0.0), vec2(1.0));
\tif (clamped != in_guv) {
\t\tout_color = vec4(0.0, 0.0, 0.0, 1.0);
\t\treturn;
\t}
""",
      "black outside the source texture")

print(f"\n{edits} edit(s) applied -- now reconfigure and build")
