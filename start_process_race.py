import sys
sys.path.insert(0, "tests/scripts")
import test_build_helpers

print(test_build_helpers.run_helper("Write-Output fine"))
try:
    test_build_helpers.run_helper("Start-Process -FilePath 'no such program.exe' -Wait")
except AssertionError as error:
    print(error)
