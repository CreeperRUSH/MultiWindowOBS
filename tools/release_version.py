"""A GitHub Release tag may prefix its SemVer version with a lowercase v."""
import re
import sys

NUMBER = r'(?:0|[1-9][0-9]*)'
IDENT = r'[0-9A-Za-z-]+'
SEMVER = re.compile(rf'{NUMBER}\.{NUMBER}\.{NUMBER}(?:-(?P<pre>{IDENT}(?:\.{IDENT})*))?(?:\+{IDENT}(?:\.{IDENT})*)?')


def version_number(text):
    match = SEMVER.fullmatch(text) if isinstance(text, str) else None
    if not match or any(part.isdigit() and len(part) > 1 and part.startswith('0')
                        for part in (match['pre'] or '').split('.')):
        raise ValueError('Expected a semantic version such as 1.2.3 or 1.2.3-rc.1')
    return text


def from_tag(tag):
    return version_number(tag.removeprefix('v'))


def artifact_id(build_id, plugin_sha):
    # Use only portable asset-name characters. SemVer has no underscores.
    return build_id.replace('+', '_') + '-' + plugin_sha[:12]


def windows_zip_name(build_id, dll_sha):
    return f'app-multiwindow-capture-{artifact_id(build_id, dll_sha)}-win64.zip'


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit('Expected one Release tag')
    try:
        print(from_tag(sys.argv[1]))
    except ValueError as error:
        sys.exit(str(error))
