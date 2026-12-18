"""Wired flashing helper with default factory identity preservation.
Requires esptool installed. Does not guess COM port. Explicit first-install
migration may erase the former cache area that overlaps the new factory area.
First use: --port COM11 --release <profile-folder> --first-install
Existing new-layout devices: omit --first-install (backup/readback factory).
"""
import argparse, contextlib, datetime, hashlib, json, subprocess, sys
from pathlib import Path
import flash_identify
SEGMENTS=((0,'bootloader.bin'),(0x8000,'partition-table.bin'),(0x20000,'app.bin'))
DEFAULT_BAUD=2000000
BAUD_RATES=(115200,460800,921600,1000000,2000000)
FLASH_SIZE=0x400000
FLASH_STAGES={
 'connecting':'连接芯片并核对 MAC', 'backup':'读取整片 Flash 备份',
 'erase_region':'迁移分区并擦除旧缓存区', 'write':'写入固件',
 'verify':'校验固件写入内容', 'preservation':'复核原有设置与身份区',
 'restarting':'重启面板',
}

def flash_progress(stage,done=0,total=0):
 return {'stage':stage,'message':FLASH_STAGES[stage],'bytes_done':done,'bytes_total':total}

def esptool_arguments(port,*args,baud=DEFAULT_BAUD):
 if baud not in BAUD_RATES:raise ValueError('unsupported flashing baud rate')
 return ['--chip','esp32c3','--port',port,'--baud',str(baud),*map(str,args)]

def command(port,*args,baud=DEFAULT_BAUD):
 cmd=[sys.executable,'-m','esptool',*esptool_arguments(port,*args,baud=baud)]
 subprocess.run(cmd,check=True)

_DEFAULT_COMMAND=command

@contextlib.contextmanager
def flash_session(port,baud,expected_mac=None,tool_main=None,*,start_app=False,progress=None):
 """Keep one serial handle and stub alive across identity/backup/write/readback.

 esptool 4 supports main(argv, esp=connected_loader). --no-stub prevents
 re-upload, while no_reset_stub keeps the same stub and application stopped.
 """
 if baud not in BAUD_RATES:raise ValueError('unsupported flashing baud rate')
 if progress:progress(flash_progress('connecting'))
 loader=flash_identify.open_rom(port)
 try:
  flash_identify.read_identity(loader,expected_mac,require_4mb=True)
  loader=loader.run_stub()
  if baud!=115200:loader.change_baud(baud)
  if tool_main is None:
   import esptool
   tool_main=esptool.main
  if progress:
   original_read=loader.read_flash
   def read_flash(offset,length,progress_fn=None):
    if (offset,length)!=(0,FLASH_SIZE):return original_read(offset,length,progress_fn)
    last=0
    def on_read(done,total):
     nonlocal last
     if progress_fn:progress_fn(done,total)
     if done>last and (done==total or done-last>=0x20000):
      last=done
      progress(flash_progress('backup',done,total))
    return original_read(offset,length,on_read)
   loader.read_flash=read_flash
  def run(selected,*args,baud=baud):
   if selected!=port:raise RuntimeError('serial port changed within flashing session')
   if progress:
    operation=args[0]
    if operation=='read_flash':
     is_backup=(int(args[1],0),int(args[2],0))==(0,FLASH_SIZE)
     progress(flash_progress('backup',total=FLASH_SIZE) if is_backup else flash_progress('preservation'))
    elif operation in ('write_flash','verify_flash','erase_region'):
     progress(flash_progress(operation.removesuffix('_flash')))
   argv=esptool_arguments(port,'--before','no_reset_no_sync','--after','no_reset_stub','--no-stub',*args,baud=baud)
   tool_main(argv,esp=loader)
  yield run
  if start_app:
   if progress:progress(flash_progress('restarting'))
   if loader.uses_usb_jtag_serial():loader.watchdog_reset()
   else:loader.hard_reset()
 finally:loader._port.close()

def flash_transport(port,baud,expected_mac,override,*,progress=None):
 # Preserve the existing no-hardware injection API. Every physical default
 # command, and every GUI job bound to an expected MAC, uses a guarded session.
 if expected_mac is not None or override is _DEFAULT_COMMAND:
  options={'progress':progress} if progress else {}
  return flash_session(port,baud,expected_mac,**options)
 return contextlib.nullcontext(override)

def validate_manifest(manifest,model='CS-L10-6K2'):
 if 'profile' in manifest and manifest['profile'] not in ('device','factory','production'):
  raise RuntimeError('unsupported firmware profile')
 if manifest.get('model', 'CS-L10-6K2')!=model:raise RuntimeError('firmware model does not match the selected product')
 if 'chip' in manifest and str(manifest['chip']).lower().replace('-','')!='esp32c3':raise RuntimeError('firmware chip mismatch')
 if 'factory_partition' in manifest and manifest['factory_partition']!={'offset':0x3f8000,'size':0x8000}:
  raise RuntimeError('unexpected factory partition')

def validate_release_images(images):
 from flash_single_bin import validate_image,partitions
 validate_image(images['bootloader.bin'])
 validate_image(images['app.bin'],True)
 if len(images['bootloader.bin'])>0x8000 or len(images['partition-table.bin'])>0x1000 or len(images['ota_data_initial.bin'])!=0x2000 or len(images['app.bin'])>0x1a0000:
  raise RuntimeError('firmware segment does not fit the expected layout')
 entries=partitions(images['partition-table.bin'])
 required={(1,2,0x9000,0x6000),(1,0,0x10000,0x2000),(0,16,0x20000,0x1a0000),
           (0,17,0x1c0000,0x1a0000),(1,2,0x3f8000,0x8000)}
 actual={(e['type'],e['subtype'],e['offset'],e['size']) for e in entries}
 if not required<=actual:raise RuntimeError('firmware partition layout is not supported')

def validate_release_metadata(manifest,images):
 if 'profile' not in manifest and 'model' not in manifest:return
 descriptor=images['app.bin'][288:352]
 if len(descriptor)!=64 or descriptor[:6]!=b'CSIV\1\0' or descriptor[7]!=0:
  raise RuntimeError('firmware product/profile descriptor is missing or invalid')
 if 'profile' in manifest and descriptor[6]!={'device':1,'factory':2,'production':3}[manifest['profile']]:
  raise RuntimeError('firmware profile differs from manifest')
 if 'model' in manifest and descriptor[8:].split(b'\0',1)[0]!=manifest['model'].encode('ascii'):
  raise RuntimeError('firmware model differs from manifest')

def load_release(release,model):
 manifest=json.loads((release/'flash_manifest.json').read_text(encoding='utf-8'))
 validate_manifest(manifest,model)
 images={}
 for _,name in SEGMENTS+((0x10000,'ota_data_initial.bin'),):
  images[name]=(release/name).read_bytes()
  if hashlib.sha256(images[name]).hexdigest()!=manifest['sha256'][name]:raise RuntimeError(f'hash mismatch {name}')
 validate_release_images(images)
 validate_release_metadata(manifest,images)
 return manifest,images

def stage_release(port,backup_dir,images):
 # Each attempt gets a separate directory, including interrupted attempts.
 stamp=datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
 backup=backup_dir/(port.replace('/','_').replace('\\','_')+'_'+stamp)
 staged=backup/'firmware';staged.mkdir(parents=True,exist_ok=False)
 for name,data in images.items():(staged/name).write_bytes(data)
 return backup,staged

def main(*,progress=None):
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--port');p.add_argument('--release',type=Path,required=True);p.add_argument('--backup-dir',type=Path,default=Path('factory_backups'));p.add_argument('--first-install',action='store_true');p.add_argument('--expected-mac');p.add_argument('--baud',type=int,choices=BAUD_RATES,default=DEFAULT_BAUD)
 p.add_argument('--model',choices=('CS-L10-6K2','CS-MB-PANEL'),default='CS-L10-6K2')
 p.add_argument('--check',action='store_true',help='validate the release without opening USB')
 args=p.parse_args()
 if not args.check and not args.port:p.error('--port is required when flashing')
 _,images=load_release(args.release,args.model)
 if args.check:
  print(f'Validated {args.model} release, hashes and flash layout.')
  return
 backup,staged=stage_release(args.port,args.backup_dir,images)
 print(f'Flash transfer baud: {args.baud}; full backup, write and readback use this rate.',flush=True)
 with flash_transport(args.port,args.baud,args.expected_mac,command,progress=progress) as run:
  flash_validated(args,images,backup,staged,run)

def flash_validated(args,images,backup,staged,command):
 command(args.port,'read_flash','0','0x400000',backup/'before_4MB.bin',baud=args.baud)
 full=(backup/'before_4MB.bin').read_bytes();old_table=full[0x8000:0x9000]
 if len(full)!=0x400000:raise RuntimeError('full Flash backup is incomplete; stop before erase/write')
 new_table=images['partition-table.bin']
 # Existing layout must already describe our factory NVS; otherwise tail bytes
 # belong to old SPIFFS, not identity. Explicit first-install permits migration.
 same=old_table[:len(new_table)]==new_table
 if args.model=='CS-MB-PANEL':
  for offset in (0x20000,0x1c0000):
   descriptor=full[offset+288:offset+352]
   if full[offset]==0xe9 and (descriptor[:6]!=b'CSIV\1\0' or
       descriptor[8:].split(b'\0',1)[0]!=b'CS-MB-PANEL'):
    raise RuntimeError('existing ESP image belongs to another or unknown product; backup saved')
 if not same and not args.first_install:raise RuntimeError('partition layout differs: full backup saved; use reviewed first-install migration')
 old_factory=full[0x3f8000:0x400000]
 (backup/'factory_before.bin').write_bytes(old_factory)
 if args.first_install and not same:
  print('First-install migration: cache format changes; previous full flash is saved.')
  # Erase only old SPIFFS region, which overlaps the new factory partition.
  # First-install is explicit permission for this migration, not routine repair.
  command(args.port,'erase_region','0x360000','0xA0000',baud=args.baud)
 pairs=[]
 for offset,name in SEGMENTS:pairs.extend((hex(offset),staged/name))
 # Reset OTA selection for full wired application replacement at ota_0, but preserve NVS.
 ota=staged/'ota_data_initial.bin'
 pairs.extend(('0x10000',ota))
 command(args.port,'write_flash','--flash_mode','dio','--flash_freq','80m','--flash_size','4MB',*pairs,baud=args.baud)
 command(args.port,'verify_flash',*pairs,baud=args.baud)
 command(args.port,'read_flash','0x3f8000','0x8000',backup/'factory_after.bin',baud=args.baud)
 after=(backup/'factory_after.bin').read_bytes()
 if same and after!=old_factory:raise RuntimeError('factory bytes changed unexpectedly')
 command(args.port,'read_flash','0x9000','0x6000',backup/'nvs_after.bin',baud=args.baud)
 if (backup/'nvs_after.bin').read_bytes()!=full[0x9000:0xf000]:raise RuntimeError('user NVS bytes changed unexpectedly')
 # First boot may initialize blank NVS metadata; use USB inspect to verify UNPROVISIONED.
 print('Verified firmware segments and factory preservation. Next: power-cycle, inspect/verify identity; first-install requires provisioning.')
if __name__=='__main__':main()
