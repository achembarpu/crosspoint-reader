"""Check bounded grouping of stopped heap-trace records."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class HeapOwnerGroupsTests(unittest.TestCase):
    def test_groups_complete_stacks_and_reports_capacity_loss(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "groups.cpp"
            source.write_text(r'''
#include "HeapOwnerGroups.h"
#include <cassert>
int main() {
  HeapOwnerGroups<2> groups;
  uintptr_t a[4] = {1, 2, 3, 4}, b[4] = {1, 2, 3, 5}, c[4] = {9, 0, 0, 0};
  groups.add(a, 10); groups.add(b, 30); groups.add(a, 25); groups.add(c, 7);
  assert(groups.size() == 2 && groups.omittedBytes() == 7 && groups.omittedAllocations() == 1);
  groups.sortByBytes();
  assert(groups[0].bytes == 35 && groups[0].allocations == 2 && groups[0].stack[3] == 4);
  assert(groups[1].bytes == 30 && groups[1].allocations == 1 && groups[1].stack[3] == 5);
  groups.clear(); groups.add(c, 11);
  assert(groups.size() == 1 && groups[0].bytes == 11 && groups.omittedBytes() == 0);
}
''')
            executable = Path(directory) / "groups"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "src/util"), str(source), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
