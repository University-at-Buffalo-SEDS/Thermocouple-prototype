#!/usr/bin/env python3
"""Install the board's hooks into CubeMX USER CODE blocks.

CubeMX preserves USER CODE blocks across regeneration, so this normally only
needs to run once. It is idempotent and safe to re-run after regenerating
(e.g. if a block was renamed by a CubeMX upgrade). `--check` exits non-zero
when any hook is missing; tests/test_regeneration_safety.py uses it.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

# (file, USER CODE block name, body). Bodies replace the block's contents.
HOOKS = [
    ("Core/Src/main.c", "Includes", '#include "board.h"'),
    ("Core/Src/main.c", "1", "  board_early_init();"),
    ("Core/Src/main.c", "SysInit", "  board_clock_check();"),
    ("Core/Src/main.c", "2", "  fw_run(); /* App/Src/app.c, or HwTest/Src/main.c; never returns */"),
    ("Core/Src/main.c", "Error_Handler_Debug", "  board_error_handler();"),
    # NMI: a flash ECC error that LaunchCore's guarded reads count (two
    # bootloader copies); the application replaces the weak default.
    ("Core/Src/stm32u5xx_it.c", "0", """/* The application replaces this (App/Src/app.c): a double ECC error in flash,
 * a word torn by a power loss, is an NMI that it clears and counts for
 * LaunchCore's guarded reads. Elsewhere (hardware test) an NMI stops here. */
__attribute__((weak)) void board_nmi(void)
{
  while (1)
  {
  }
}"""),
    ("Core/Src/stm32u5xx_it.c", "NonMaskableInt_IRQn 0", "  board_nmi();"),
    ("Core/Src/stm32u5xx_it.c", "NonMaskableInt_IRQn 1", "  /* board_nmi() returns once it has cleared a flash ECC error. */"),
]


def block_re(name):
    esc = re.escape(name)
    return re.compile(r"(/\* USER CODE BEGIN " + esc + r"\s*\*/)(.*?)([ \t]*/\* USER CODE END " + esc + r"\s*\*/)",
                      re.S)


def apply(check_only=False):
    missing = []
    changed = set()
    for rel, name, body in HOOKS:
        path = ROOT / rel
        text = path.read_text()
        m = block_re(name).search(text)
        if not m:
            missing.append(f"{rel}: no USER CODE block '{name}'")
            continue
        if body.strip() in m.group(2):
            continue
        if check_only:
            missing.append(f"{rel}: hook missing in block '{name}'")
            continue
        new = m.group(1) + "\n" + body + "\n" + m.group(3)
        text = text[: m.start()] + new + text[m.end():]
        path.write_text(text)
        changed.add(rel)
    return missing, changed


def main():
    check = "--check" in sys.argv
    missing, changed = apply(check)
    for c in sorted(changed):
        print(f"updated {c}")
    for m in missing:
        print(m, file=sys.stderr)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
