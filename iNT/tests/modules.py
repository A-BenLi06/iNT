"""Check the direction of local C++ includes without requiring a compiler."""
from graphlib import TopologicalSorter
from pathlib import Path
import re
import unittest


SRC = Path(__file__).resolve().parents[1] / "src"
INCLUDE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)


class ModuleBoundaries(unittest.TestCase):
    def test_local_includes(self):
        edges = {}
        for source in SRC.glob("*/*"):
            if source.suffix not in {".hpp", ".cpp", ".inc"}:
                continue
            module = source.parent.name
            imports = edges.setdefault(module, set())
            for name in INCLUDE.findall(source.read_text(encoding="utf-8")):
                if name.startswith("kernel/"):  # iDroid include directory
                    continue
                target = (source.parent / name).resolve()
                self.assertTrue(target.is_file(), f"{source.name} includes missing {name}")
                if target.is_relative_to(SRC) and target.parent.name != module:
                    imports.add(target.parent.name)

        # Only the entry point can assemble the desktop and execution backends.
        for module, imports in edges.items():
            self.assertFalse(imports & {"windows", "execution"}, (module, imports))
        self.assertLessEqual(edges["runtime"], {"guest"})
        self.assertNotIn("darwin", edges["windows"])
        TopologicalSorter(edges).prepare()  # raises CycleError with the actual path


if __name__ == "__main__":
    unittest.main()
