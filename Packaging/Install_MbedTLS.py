"""Download and statically build the portable Mbed TLS LTS library."""
from pathlib import Path
import hashlib,json,shutil,subprocess,tarfile,urllib.request
base=Path(__file__).resolve().parents[1];deps=base/'.deps/mbedtls';deps.mkdir(parents=True,exist_ok=True)
tag='mbedtls-3.6.7'
release=json.load(urllib.request.urlopen(f'https://api.github.com/repos/Mbed-TLS/mbedtls/releases/tags/{tag}',timeout=30))
asset=next(a for a in release['assets'] if a['name']==tag+'.tar.bz2')
archive=deps/asset['name']
with urllib.request.urlopen(asset['browser_download_url'],timeout=60) as response,archive.open('wb') as out:shutil.copyfileobj(response,out)
sha=hashlib.sha256(archive.read_bytes()).hexdigest()
expected=urllib.request.urlopen(f'https://github.com/Mbed-TLS/mbedtls/releases/download/{tag}/{tag}-sha256sum.txt',timeout=30).read().decode()
if not any(line.split()[0]==sha and asset['name'] in line for line in expected.splitlines()):raise RuntimeError('Mbed TLS release checksum mismatch')
if asset.get('digest') and asset['digest']!='sha256:'+sha:raise RuntimeError('Mbed TLS asset digest mismatch')
source=deps/'source';source.mkdir(exist_ok=True)
with tarfile.open(archive) as tar:
    for item in tar.getmembers():
        if item.issym() or item.islnk() or not (item.isdir() or item.isfile()):continue
        parts=Path(item.name).parts[1:]
        if not parts:continue
        target=source.joinpath(*parts).resolve()
        if not target.is_relative_to(source.resolve()):raise RuntimeError('Unsafe archive path')
        if item.isdir():target.mkdir(parents=True,exist_ok=True)
        else:
            target.parent.mkdir(parents=True,exist_ok=True)
            with tar.extractfile(item) as src,target.open('wb') as out:shutil.copyfileobj(src,out)
(deps/'SOURCE.json').write_text(json.dumps({'tag':tag,'url':asset['browser_download_url'],'sha256':sha},indent=2))
import platform
system=platform.system().lower()
build=deps/('build-source-'+system)
shutil.copytree(source,build,dirs_exist_ok=True,ignore=shutil.ignore_patterns('*.o','*.a'))
subprocess.run(['make','-C',str(build/'library'),'-f','Makefile','-j4','static','CC=gcc','AR=ar'],check=True)
lib=deps/'lib'/system;lib.mkdir(parents=True,exist_ok=True)
for item in (build/'library').glob('*.a'):shutil.copy2(item,lib/item.name)
print('Mbed TLS static libraries installed:',lib)
