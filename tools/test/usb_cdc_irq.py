#!/usr/bin/env python3
"""Run the linked STM32F072 USB interrupt path offline (Unicorn, pyelftools)."""
import argparse
from pathlib import Path
from struct import pack, unpack

from elftools.elf.elffile import ELFFile
from unicorn import (Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE,
                     UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE)
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M0, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP)

FLASH = 0x08000000
RAM = 0x20000000
USB = 0x40005C00
PMA = USB + 0x400
ISTR = USB + 0x44
CTR_RX = 0x8000
CTR_TX = 0x0080
SETUP = 0x0800
RX_VALID = 0x3000
RX_NAK = 0x2000
TX_VALID = 0x0030
TX_NAK = 0x0020

# Offsets from the STM32F072 definitions in stm32f0xx_hal_pcd.h and usbd_def.h.
PCD_IN_EP, PCD_OUT_EP, PCD_EP_SIZE, PCD_EP_PMA = 40, 264, 28, 4
PCD_DEVICE = 540
DEVICE_CLASS = 532
DEVICE_STATE = 508
PMA_EP0_OUT, PMA_EP0_IN, PMA_EP1_OUT, PMA_EP1_IN = 0x18, 0x58, 0x110, 0xc0


class UsbController:
    """Only the endpoint register transitions and PMA needed for these tests."""

    def __init__(self, path):
        self.cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        self.cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M0)
        self.cpu.mem_map(FLASH, 0x20000)
        self.cpu.mem_map(RAM, 0x4000)
        self.cpu.mem_map(USB & ~0xfff, 0x2000)
        with path.open('rb') as source:
            elf = ELFFile(source)
            for segment in elf.iter_segments():
                if segment['p_type'] == 'PT_LOAD' and segment['p_filesz']:
                    self.cpu.mem_write(segment['p_vaddr'], segment.data())
            self.symbols = {s.name: s['st_value']
                            for s in elf.get_section_by_name('.symtab').iter_symbols()}
        self.register_write = None
        self.fault = None
        self.cpu.hook_add(UC_HOOK_CODE, self.apply_endpoint_write)
        self.cpu.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, self.check_alignment)
        self.cpu.hook_add(UC_HOOK_MEM_WRITE, self.capture_endpoint_write, begin=USB, end=USB+0x1f)

        hpcd = self.symbols['hpcd_USB_FS']
        self.device = self.symbols['hUsbDeviceFS']
        self.cpu.mem_write(hpcd, pack('<I', USB))
        self.cpu.mem_write(hpcd + PCD_DEVICE, pack('<I', self.device))
        self.cpu.mem_write(self.device + DEVICE_CLASS, pack('<IIII', self.symbols['USBD_CDC'], 0,
                           self.symbols['USBD_Interface_fops_FS'], hpcd))
        for offset, packet in ((PCD_OUT_EP, PMA_EP0_OUT), (PCD_IN_EP, PMA_EP0_IN),
                               (PCD_OUT_EP + PCD_EP_SIZE, PMA_EP1_OUT),
                               (PCD_IN_EP + PCD_EP_SIZE, PMA_EP1_IN),
                               (PCD_IN_EP + 2*PCD_EP_SIZE, 0x100)):
            self.write_half(hpcd + offset + PCD_EP_PMA, packet)

    def read_half(self, address):
        return unpack('<H', self.cpu.mem_read(address, 2))[0]

    def write_half(self, address, value):
        self.cpu.mem_write(address, pack('<H', value))

    def check_alignment(self, cpu, _access, address, size, _value, _data):
        # Enforce the Cortex-M0 natural-alignment rule independently of Unicorn version.
        assert not PMA <= address < PMA + 0x400 or size == 2, 'PMA requires halfword access'
        if size in (2, 4) and address % size:
            self.fault = (cpu.reg_read(UC_ARM_REG_PC), address, size)
            cpu.emu_stop()

    def capture_endpoint_write(self, _cpu, _access, address, size, value, _data):
        assert size == 2
        self.register_write = (address, self.read_half(address), value)

    def apply_endpoint_write(self, _cpu, _address, _size, _data):
        if self.register_write is None:
            return
        address, old, written = self.register_write
        self.register_write = None
        # STM32 EPnR has toggle-on-one status/DTOG and clear-on-zero CTR bits.
        value = (written & 0x070f) | ((old ^ written) & 0x7070)
        value |= old & written & (CTR_RX | CTR_TX)
        if value & CTR_RX:
            value |= old & SETUP
        self.write_half(address, value)
        if not value & (CTR_RX | CTR_TX):
            self.write_half(ISTR, self.read_half(ISTR) & ~0x801f)

    def run(self, symbol, operation):
        self.cpu.reg_write(UC_ARM_REG_SP, RAM + 0x4000)
        self.cpu.reg_write(UC_ARM_REG_LR, FLASH | 1)
        self.cpu.emu_start(self.symbols[symbol] | 1, FLASH, count=20000)
        if self.fault:
            pc, address, size = self.fault
            raise AssertionError(f'{operation}: unaligned {size}-byte access at '
                                 f'PC {pc:#010x} to {address:#010x}')
        assert self.cpu.reg_read(UC_ARM_REG_PC) == FLASH, f'{operation}: {symbol} did not return'

    def irq(self, operation):
        self.run('USB_IRQHandler', operation)

    def out(self, endpoint, packet, setup=False):
        register = USB + 4*endpoint
        flags = self.read_half(register)
        assert setup or flags & RX_VALID == RX_VALID, f'OUT{endpoint} is not armed'
        pma_offset = PMA_EP1_OUT if endpoint else PMA_EP0_OUT
        self.cpu.mem_write(PMA + pma_offset, packet + (b'\x99' if len(packet) % 2 else b''))
        self.write_half(PMA + 8*endpoint + 6, len(packet))
        self.write_half(register, (flags & ~RX_VALID) | RX_NAK | CTR_RX | (SETUP if setup else 0))
        self.write_half(ISTR, 0x8010 | endpoint)
        self.irq(f'OUT{endpoint} {packet.hex()}')

    def status_in(self):
        assert self.read_half(USB) & TX_VALID == TX_VALID, 'EP0 did not arm its IN status'
        assert self.read_half(PMA + 2) == 0, 'EP0 status was not a zero-length packet'
        self.write_half(USB, (self.read_half(USB) & ~TX_VALID) | TX_NAK | CTR_TX)
        self.write_half(ISTR, 0x8000)
        self.irq('EP0 IN status completion')

    def control(self, request_type, request, value=0, packet=b''):
        self.out(0, pack('<BBHHH', request_type, request, value, 0, len(packet)), setup=True)
        if packet:
            self.out(0, packet)
        self.status_in()

    def assert_byte(self, name, value):
        address = self.symbols[name]
        assert self.cpu.mem_read(address, 1) == bytes([value]), f'unexpected {name}'

    def assert_console_tx(self, packet):
        # Exercise the real FreeRTOS TX queue and SOF callback with the startup
        # state already initialized. This fixture does not boot the scheduler.
        critical_nesting = self.symbols['uxCriticalNesting']
        self.cpu.mem_write(critical_nesting, pack('<I', 0))
        source = self.symbols['UserRxBufferFS']
        assert self.cpu.mem_read(source, len(packet)) == packet
        self.cpu.mem_write(self.symbols['UserTxBufferFS'], b'\x55'*64)
        cdc_write = next(name for name in self.symbols if name.split('.')[0] == 'CDC_Write')
        self.cpu.reg_write(UC_ARM_REG_R0, source)
        self.cpu.reg_write(UC_ARM_REG_R1, len(packet))
        self.run(cdc_write, 'queue console reply')
        self.write_half(ISTR, 0x0200)  # Start of frame
        self.irq('SOF with console reply')
        assert self.read_half(USB + 4) & TX_VALID == TX_VALID, 'bulk IN was not armed'
        assert self.read_half(PMA + 8 + 2) == len(packet), 'bulk IN length differs'
        assert self.cpu.mem_read(PMA + PMA_EP1_IN, len(packet)+1) == packet+b'\x00'


def check(path):
    usb = UsbController(path)
    usb.write_half(ISTR, 0x0400)
    usb.irq('bus reset')
    usb.control(0x00, 0x05, 5)  # SET_ADDRESS
    usb.control(0x00, 0x09, 1)  # SET_CONFIGURATION
    assert usb.cpu.mem_read(usb.device + DEVICE_STATE, 1) == b'\x03'
    usb.control(0x21, 0x20, packet=pack('<IBBB', 115200, 0, 0, 8))  # SET_LINE_CODING
    for control_lines in (1, 3, 1):
        usb.control(0x21, 0x22, control_lines)  # SET_CONTROL_LINE_STATE
        usb.assert_byte('rxDtr', 1)
    print(f'{path}: SET_LINE_CODING and DTR/RTS transitions acknowledged on EP0', flush=True)
    rx = usb.symbols['UserRxBufferFS']
    packet = b':status\r\n'
    usb.cpu.mem_write(rx, b'\x55'*64)
    usb.out(1, packet)
    usb.assert_byte('rxLength', len(packet))
    assert usb.cpu.mem_read(rx, len(packet)+1) == packet+b'\x55', 'odd OUT overwrote its buffer tail'
    assert usb.read_half(USB + 4) & RX_VALID == RX_NAK, 'OUT should NAK until the task drains it'
    for control_lines in (3, 1):
        usb.control(0x21, 0x22, control_lines)  # Changing only RTS must preserve the pending packet.
        usb.assert_byte('rxLength', len(packet))
    usb.control(0x21, 0x22, 0)
    usb.assert_byte('rxLength', 0)
    usb.control(0x21, 0x22, 1)
    usb.out(1, bytes(range(64)))
    usb.assert_byte('rxLength', 64)
    assert usb.cpu.mem_read(rx, 64) == bytes(range(64))
    usb.assert_console_tx(bytes(range(5)))
    print(f'{path}: CDC OUT delivered exact odd and full-size packets, and SOF armed bulk IN')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', type=Path)
    check(parser.parse_args().elf)
