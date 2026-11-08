"""Create a short-lived localhost-only self-signed certificate for development."""
from pathlib import Path
import os,shutil,subprocess,sys
base=Path(__file__).resolve().parents[1]
folder=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else base.parents[3]/'Resources/Network/TLS'
folder.mkdir(parents=True,exist_ok=True)
certificate=folder/'server.crt';key=folder/'server.key'
if certificate.exists() or key.exists():raise SystemExit('Refusing to overwrite an existing certificate or key')
openssl=shutil.which('openssl')
if not openssl and os.name=='nt':
    candidate=Path('C:/Program Files/Git/usr/bin/openssl.exe')
    if candidate.is_file():openssl=str(candidate)
if not openssl:raise SystemExit('Install the OpenSSL command-line tool, or provide your own PEM certificate and private key')
subprocess.run([openssl,'req','-x509','-newkey','rsa:2048','-sha256','-nodes','-days','7','-subj','/CN=localhost','-addext','subjectAltName=DNS:localhost,IP:127.0.0.1','-keyout',str(key),'-out',str(certificate)],check=True)
print('Development-only self-signed localhost certificate:',certificate)
print('Configure a publicly trusted certificate for public deployments.')
