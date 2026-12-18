"""Compile the production USB bridge and the isolated factory parser with host IO."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
service = (root / 'full/factory_service.c').read_text(encoding='utf-8')
parser = service[service.index('static void serial_byte('):service.index('static void factory_task(')]
assert 'panel_cdc(' not in service and 'cdc_request(' not in service
owner = (root / 'main/panel_bus.c').read_text(encoding='utf-8')
assert owner.index('if(!usb_upgrade_step())') < owner.index('if(usb_normal_step())') < owner.index('queued_command_t cancelled;')
factory = root.parent / 'esp32_direct/main/factory'
path = root / 'tmp/usb_pc_test.c'
path.parent.mkdir(exist_ok=True)
scheduler = owner[owner.rindex('typedef struct {', 0, owner.index('} background_block_t;')):owner.index('esp_err_t panel_bus_start(')]
harness = (root / 'tests/usb_bridge_test.c').read_text(encoding='utf-8-sig')
scheduler = scheduler.replace('#include "panel_usb_bridge.inc"', '')
stubs = (root / 'tests/usb_owner_test.inc').read_text(encoding='utf-8-sig')
path.write_text(harness.replace('int main(void){', stubs + '\n#define poll_parallel(now) false\n' + scheduler + 'int main(void){') + parser, encoding='utf-8')
exe = path.with_suffix('.exe')
subprocess.run([sys.argv[1], '-std=c11', '-Wall', '-Wextra', '-Werror', '-I'+str(root/'main'),
                '-I'+str(factory), str(path), str(root/'main/panel_modbus.c'),
                str(root/'main/panel_model.c'), str(root/'main/panel_control.c'), str(root/'main/panel_catalog.c'), str(factory/'factory_wire.c'), '-o', str(exe)], check=True)
subprocess.run([str(exe)], check=True)
