"""编译真实 TMCStepper 串口路径并检查 CRC 和有界清理"""
import argparse
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'build' / 'migration-checks'


def check(cxx):
    OUT.mkdir(parents=True, exist_ok=True)
    stub = ROOT / 'tests' / 'migration' / 'tmcstepper_uart'
    lib = ROOT / 'libraries' / 'TMCStepper' / 'src'
    exe = OUT / 'tmc_uart_crc.exe'
    subprocess.run([
        cxx, '-std=c++11', '-DARDUINO=10800', '-I' + str(stub), '-I' + str(lib),
        str(stub / 'read.cpp'), str(lib / 'source' / 'TMC2208Stepper.cpp'),
        str(lib / 'source' / 'DRV_STATUS.cpp'), '-o', str(exe),
    ], check=True, timeout=60)
    subprocess.run([str(exe)], check=True, timeout=5)
    print('tmc_uart_crc: PASS', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', default='g++')
    check(parser.parse_args().cxx)
