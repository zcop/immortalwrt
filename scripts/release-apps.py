#!/usr/bin/env python3
"""Refresh release UI packages and verify the versions included in images."""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys


PRIVATE_FEEDS = {'zcoptheme': ('luci-app-zcop-dashboard', 'luci-theme-zcop'), 'zcore': ('zcore',)}
PRIVATE_PACKAGES = tuple(package for packages in PRIVATE_FEEDS.values() for package in packages)
PUBLIC_PACKAGES = ('luci-base', 'luci-theme-bootstrap')


def git(feed, *arguments):
    return subprocess.check_output(['git', '-C', str(feed), *arguments], text=True).strip()


def app_state(root, name):
    feed = root / 'feeds' / name
    if git(feed, 'status', '--porcelain'):
        raise ValueError(f'Preserve or commit local changes in {feed} before preparing release apps')
    versions = {}
    for package in PRIVATE_FEEDS[name]:
        recipe = feed / package / 'Makefile'
        fields = dict(re.findall(
            r'^PKG_(VERSION|RELEASE)\s*:?=\s*([A-Za-z0-9.+_~-]+)\s*(?:#.*)?$',
            recipe.read_text(), re.MULTILINE))
        if fields.keys() != {'VERSION', 'RELEASE'}:
            raise ValueError(f'Expected literal PKG_VERSION and PKG_RELEASE in {recipe}')
        versions[package] = f'{fields["VERSION"]}-r{fields["RELEASE"]}'
    return {'revision': git(feed, 'rev-parse', 'HEAD'), 'versions': versions}


def validate_packages(packages, edition, source):
    required = PRIVATE_PACKAGES if edition == 'private' else PUBLIC_PACKAGES
    for package in required:
        if package not in packages:
            raise ValueError(f'{source} is missing {package}')
    if edition == 'public':
        for package in PRIVATE_PACKAGES:
            if package in packages:
                raise ValueError(f'{source} includes private package {package}')


def validate_config(config, edition):
    options = dict(re.findall(r'^CONFIG_PACKAGE_(.+)=([ym])$', config.read_text(), re.MULTILINE))
    validate_packages({name for name, value in options.items() if value == 'y'}, edition, config)
    if edition == 'public':
        for package in PRIVATE_PACKAGES:
            if options.get(package) == 'm':
                raise ValueError(f'{config} enables private package {package} as a module')


def release_state(root, edition):
    feeds = {name: app_state(root, name) for name in PRIVATE_FEEDS} if edition == 'private' else {}
    return {'edition': edition, 'feeds': feeds}


def prepare(root, record, edition):
    config = root / '.config'
    if not config.is_file():
        raise ValueError('Select a device profile before preparing release apps')
    record.unlink(missing_ok=True)
    environment = {**os.environ, 'TOPDIR': str(root)}
    if edition == 'private':
        for name in PRIVATE_FEEDS:
            feed = root / 'feeds' / name
            if feed.exists() and git(feed, 'status', '--porcelain'):
                raise ValueError(f'Preserve or commit local changes in {feed} before refreshing it')
        for name in PRIVATE_FEEDS:
            for args in [('update', name), ('install', '-a', '-p', name)]:
                subprocess.run([str(root / 'scripts/feeds'), *args], cwd=root, env=environment, check=True)
    enabled = PRIVATE_PACKAGES if edition == 'private' else PUBLIC_PACKAGES
    disabled = () if edition == 'private' else PRIVATE_PACKAGES
    symbols = ['CONFIG_ZCOP_DASHBOARD', *('CONFIG_PACKAGE_' + package for package in (*enabled, *disabled))]
    previous = re.compile(r'^(?:# )?(' + '|'.join(map(re.escape, symbols)) + r')(?:=| is not set$)')
    lines = [line for line in config.read_text().splitlines() if not previous.match(line)]
    lines.append('CONFIG_ZCOP_DASHBOARD=y' if edition == 'private' else '# CONFIG_ZCOP_DASHBOARD is not set')
    lines.extend(f'CONFIG_PACKAGE_{package}=y' for package in enabled)
    lines.extend(f'# CONFIG_PACKAGE_{package} is not set' for package in disabled)
    config.write_text('\n'.join(lines) + '\n')
    expected = release_state(root, edition)
    subprocess.run(['make', 'defconfig'], cwd=root, env=environment, check=True)
    validate_config(config, edition)
    if edition == 'private':
        targets = [f'package/feeds/{name}/{package}/clean'
                   for name, packages in PRIVATE_FEEDS.items() for package in packages]
        subprocess.run(['make', *targets], cwd=root, env=environment, check=True)
        if release_state(root, edition) != expected:
            raise ValueError('Private feeds changed during release preparation')
    record.parent.mkdir(parents=True, exist_ok=True)
    temporary = record.with_name(record.name + '.tmp')
    temporary.write_text(json.dumps(expected, indent=2) + '\n')
    temporary.replace(record)


def check(root, record, config, manifests, edition):
    expected = json.loads(record.read_text())
    if release_state(root, edition) != expected:
        raise ValueError('Release edition or feed state differs from the release record')
    validate_config(config, edition)
    for manifest in manifests:
        installed = {}
        for line in manifest.read_text().splitlines():
            package, separator, version = line.partition(' - ')
            if separator:
                installed[package] = version
        validate_packages(installed, edition, manifest)
        for feed in expected['feeds'].values():
            for package, version in feed['versions'].items():
                if installed[package] != version:
                    raise ValueError(f'{manifest} contains {package} {installed[package]}, expected {version}')
        print(f'App versions verified in {manifest}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('prepare', 'check'))
    parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--record', type=Path, required=True)
    parser.add_argument('--edition', choices=('public', 'private'), help='override the edition selected in .config')
    parser.add_argument('--config', type=Path)
    parser.add_argument('--manifest', type=Path, nargs='+')
    arguments = parser.parse_args()
    root = arguments.root.resolve()
    if arguments.action == 'check' and not arguments.manifest:
        parser.error('check requires --manifest')
    try:
        config = arguments.config if arguments.action == 'check' and arguments.config else root / '.config'
        edition = arguments.edition
        if edition is None:
            edition = 'private' if 'CONFIG_ZCOP_DASHBOARD=y' in config.read_text().splitlines() else 'public'
        if arguments.action == 'prepare':
            prepare(root, arguments.record.resolve(), edition)
        else:
            check(root, arguments.record.resolve(), config, arguments.manifest, edition)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f'Release app check failed — {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
