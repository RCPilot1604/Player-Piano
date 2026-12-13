"""Create local TLS credentials and a USB-only Player Piano provision header."""

import argparse
import ipaddress
import secrets
import shutil
import subprocess
from pathlib import Path


def openssl(executable, directory, *arguments):
    subprocess.run([executable, *arguments], cwd=directory, check=True)


def static_network(address, gateway, prefix_length):
    if gateway is None:
        return ""
    network = ipaddress.IPv4Network((address, prefix_length), strict=False)
    if gateway not in network or gateway in (network.network_address, network.broadcast_address, address):
        raise ValueError("Choose a gateway in the same subnet with a different usable address.")
    if address in (network.network_address, network.broadcast_address):
        raise ValueError("Choose a usable IPv4 address for the piano.")
    return (
        f'#define PIANO_OTA_STATIC_IP "{address}"\n'
        f'#define PIANO_OTA_GATEWAY "{gateway}"\n'
        f'#define PIANO_OTA_NETMASK "{network.netmask}"\n'
    )


def provision(address, executable, project, network_settings):
    include = project / "include"
    header = include / "OtaProvision.h"
    if not (include / "Passwords.h").is_file():
        raise SystemExit("Create include/Passwords.h with your local Wi-Fi and playback settings first.")
    if header.exists():
        raise SystemExit("include/OtaProvision.h already exists. Archive it before replacing credentials.")

    directory = project / ".pio" / "ota-provision"
    directory.mkdir(parents=True, exist_ok=False, mode=0o700)
    extensions = directory / "server.cnf"
    extensions.write_text(
        f"subjectAltName=IP:{address}\n"
        "basicConstraints=critical,CA:FALSE\n"
        "keyUsage=critical,digitalSignature\n"
        "extendedKeyUsage=serverAuth\n",
        encoding="ascii",
    )
    openssl(executable, directory, "req", "-x509", "-newkey", "ec", "-pkeyopt",
            "ec_paramgen_curve:P-256", "-nodes", "-days", "1825", "-sha256",
            "-subj", "/CN=Player Piano OTA CA", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-keyout", "ca.key", "-out", "ca.pem")
    openssl(executable, directory, "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256",
            "-nodes", "-subj", f"/CN={address}", "-keyout", "server.key", "-out", "server.csr")
    openssl(executable, directory, "x509", "-req", "-in", "server.csr", "-CA", "ca.pem",
            "-CAkey", "ca.key", "-CAcreateserial", "-days", "365", "-sha256",
            "-extfile", extensions.name, "-out", "server.pem")
    openssl(executable, directory, "verify", "-CAfile", "ca.pem", "-verify_ip", str(address), "server.pem")

    token = secrets.token_hex(32)
    certificate = (directory / "server.pem").read_text(encoding="ascii")
    private_key = (directory / "server.key").read_text(encoding="ascii")
    with (directory / "token.txt").open("x", encoding="ascii") as output:
        output.write(token + "\n")
    with header.open("x", encoding="ascii") as output:
        output.write(
            '#pragma once\n#include "Passwords.h"\n'
            '#ifndef PIANO_SERVER_PORT\n#define PIANO_SERVER_PORT 1234\n#endif\n'
            f'{network_settings}'
            f'inline constexpr char PIANO_OTA_TOKEN[] = "{token}";\n'
            f'inline constexpr char PIANO_OTA_CERTIFICATE[] = R"pem({certificate})pem";\n'
            f'inline constexpr char PIANO_OTA_PRIVATE_KEY[] = R"pem({private_key})pem";\n'
        )
    print(f"Created {header}")
    print(f"Trust {directory / 'ca.pem'} on the upload computer and use {directory / 'token.txt'} at https://{address}:8443/")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("address", type=ipaddress.IPv4Address, help="IPv4 address for the ESP32 certificate")
    parser.add_argument("--gateway", type=ipaddress.IPv4Address, help="Set a static address using this gateway")
    parser.add_argument("--prefix-length", type=int, default=24, choices=range(1, 31), metavar="BITS",
                        help="Static IPv4 subnet prefix length (default: 24)")
    parser.add_argument("--openssl", default=shutil.which("openssl"), help="OpenSSL executable")
    options = parser.parse_args()
    if not options.openssl:
        parser.error("OpenSSL is required. Pass its path with --openssl.")
    try:
        network_settings = static_network(options.address, options.gateway, options.prefix_length)
    except ValueError as error:
        parser.error(str(error))
    provision(options.address, options.openssl, Path(__file__).resolve().parents[1], network_settings)


if __name__ == "__main__":
    main()
