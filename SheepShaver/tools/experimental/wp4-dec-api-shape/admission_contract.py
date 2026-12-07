# SPDX-License-Identifier: MIT
"""Validate a separately reviewed, registered, one-use research packet.

These local assertions bind evidence to bytes; they cannot prove a review was
independent or a registration was actually published. The operator must verify
those claims before writing a release. No function here launches a guest.
"""
import hashlib
import json
from pathlib import Path
import re

# The packet cannot select the program that authenticates its own registration.
# This exact local installation was independently identified; an upgrade must
# be re-reviewed instead of trusting a packet-provided replacement.
TRUSTED_GH = Path('/opt/homebrew/Cellar/gh/2.96.0/bin/gh')
TRUSTED_GH_SHA256 = '02d2d4a85241c6a8c0b77ebb1ec76fc723caf7fb128e00915b306b968847cba1'

# Where registrations live: a GitHub repository and issue. WHY (technical): this
# module used to hard-code the private development repository, so a checkout of
# the public repository (#3646) would have checked registrations against a
# repository its users cannot read. The target is now resolved, never
# hard-coded: NS_ADMISSION_REPO=owner/name wins, else the GitHub `origin` remote
# of the checkout this packet was built from (config['source_root'], which the
# runner pins to the tracked helper head); NS_ADMISSION_ISSUE overrides the
# issue, default 3256. WHY (plain): the check must look where the maintainer
# actually registered the run.
# MAINTAINER-ONLY: this study, its registrations and issue 3256 live in the
# private development archive (khawkins98/NewSheep). From a public checkout,
# run it only with NS_ADMISSION_REPO=khawkins98/NewSheep and gh access to that
# archive; in the public repository issue 3256 does not exist or is unrelated.
# The runner resolves the target once, before it spends the one-use token, and
# records it in the latch and the token claim; the admitted re-exec (whose
# environment is scrubbed) reads it from there instead of re-resolving, so the
# decision cannot silently change between the two processes.
# Limits: the packet still cannot choose the gh program. Resolving the target
# does not prove a registration is genuine; fetch_registration does.
REPO_ENV = 'NS_ADMISSION_REPO'
ISSUE_ENV = 'NS_ADMISSION_ISSUE'
REGISTRATION_ISSUE = 3256
_REPO_NAME = re.compile(r'[A-Za-z0-9][A-Za-z0-9-]{0,38}/[A-Za-z0-9._-]{1,100}\Z')
_GITHUB_ORIGIN = re.compile(
    r'(?:https://github\.com/|git@github\.com:|ssh://git@github\.com/)([^/\s]+/[^/\s]+?)(?:\.git)?/?\Z')
# Known pre-registry packets are reserved permanently, including the failed A.
HISTORICAL_TOKENS = frozenset({'af19537f9afe08e596ba135a4183775d',
                               '6b4c9e3746a8007fae77453a521ab45d',
                               'bbb8cac81a9201800c9c48e956c4178d'})
REQUIRED = {'runner.py', 'admission_contract.py', 'lease_custody.py', 'pid_identity.py', 'guard.py', 'check.py',
            'load_contract.py', 'matrix.json', 'prereg.md', 'fixture.rom',
            'layout.json', 'probe.c', 'probe.dylib', 'make_fixture.py'}

def need(condition, message):
    if not condition:
        raise ValueError(message)

def _unique_pairs(pairs):
    result = {}
    for key, value in pairs:
        need(key not in result, 'duplicate JSON key: ' + key)
        result[key] = value
    return result

def read_json(path):
    return json.loads(Path(path).read_text(), object_pairs_hook=_unique_pairs)

def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for block in iter(lambda: f.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()

def verify_inputs(packet, expected_manifest=None):
    packet = Path(packet).resolve()
    manifest_path = packet / 'artifact-sha256.json'
    manifest_hash = digest(manifest_path)
    need(expected_manifest is None or manifest_hash == expected_manifest,
         'input manifest changed during admission')
    manifest = read_json(manifest_path)
    need(isinstance(manifest, dict) and REQUIRED <= set(manifest), 'incomplete input manifest')
    for name, expected in manifest.items():
        path = Path(name)
        need(not path.is_absolute() and len(path.parts) == 1 and name not in ('.', '..'),
             'packet input must be a single relative filename')
        need(isinstance(expected, str) and re.fullmatch(r'[0-9a-f]{64}', expected),
             'invalid input digest')
        need((packet / path).is_file() and not (packet / path).is_symlink(), 'input missing or symlink')
        need(digest(packet / path) == expected, 'sealed input changed: ' + name)
    config = read_json(packet / 'matrix.json')
    inputs = config.get('inputs')
    need(isinstance(inputs, dict) and inputs and all(name in manifest and manifest[name] == value
         for name, value in inputs.items()), 'matrix inputs differ from sealed inputs')
    cells = config.get('cells')
    need(isinstance(cells, list) and len(cells) == 1, 'exactly one reviewed cell required')
    cell = cells[0]
    need(isinstance(cell, dict) and isinstance(cell.get('id'), str) and
         re.fullmatch(r'[A-Za-z0-9_-]{1,32}', cell['id']) and
         isinstance(cell.get('run'), str) and re.fullmatch(r'[0-9a-f]{32}', cell['run']),
         'invalid cell identity')
    need(cell['run'] not in HISTORICAL_TOKENS, 'historical token is reserved')
    return manifest_hash, config

def verify(packet, expected_manifest=None, target=None):
    """Validate the packet; `target` is the recorded registration target, else it is resolved."""
    packet = Path(packet).resolve()
    manifest_hash, config = verify_inputs(packet, expected_manifest)
    cell = config['cells'][0]
    release = read_json(packet / 'root-release.json')
    need(release.get('status') == 'AUTHORIZED' and
         type(release.get('authorized_executions')) is int and release['authorized_executions'] == 1,
         'one-use release required')
    need(release.get('packet_path') == str(packet), 'release does not bind packet path')
    need(release.get('input_manifest_sha256') == manifest_hash and
         release.get('run') == cell['run'] and release.get('cell') == cell['id'],
         'release does not bind packet/cell identity')
    target = checked_target(target) if target is not None else registration_target(config.get('source_root'))
    need(isinstance(release.get('public_registration_url'), str) and
         registration_url(target['repo'], target['issue']).fullmatch(release['public_registration_url']),
         'issue registration required (expected a comment on ' + target['repo'] + ' issue ' +
         str(target['issue']) + ')')
    review_path = Path(release.get('review_path', ''))
    need(review_path.is_absolute() and review_path.is_file() and not review_path.is_symlink(),
         'review receipt unavailable')
    need(digest(review_path) == release.get('review_sha256'), 'review receipt changed')
    review = read_json(review_path)
    need(review.get('verdict') == 'APPROVED_INDEPENDENT' and
         review.get('input_manifest_sha256') == manifest_hash and
         review.get('run') == cell['run'], 'review does not bind packet/run')
    return manifest_hash, config

REGISTRY = Path('/Users/Shared/macemu/dumps/wp4-dec-api-one-use')

def registration_payload(packet, config, release, manifest_hash):
    """The exact comment binds a reviewed packet and includes its prereg text."""
    review_path = Path(release['review_path'])
    need(review_path.is_absolute() and review_path.is_file() and not review_path.is_symlink(),
         'review receipt unavailable')
    review = read_json(review_path)
    need(review.get('verdict') == 'APPROVED_INDEPENDENT' and
         review.get('input_manifest_sha256') == manifest_hash and
         review.get('run') == config['cells'][0]['run'], 'review does not bind packet/run')
    identity = review.get('reviewer')
    need(isinstance(identity, str) and re.fullmatch(r'/root(?:/[a-z0-9_]+)*', identity),
         'reviewer agent identity missing')
    operator = config.get('operator_identity')
    need(isinstance(operator, str) and re.fullmatch(r'/root(?:/[a-z0-9_]+)*', operator),
         'operator agent identity missing')
    need(identity != operator, 'reviewer must differ from operator')
    reviewed_at = review.get('completed_utc')
    need(isinstance(reviewed_at, str) and re.fullmatch(r'[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z', reviewed_at),
         'review completion time missing')
    report_path = Path(review.get('report_path', ''))
    need(report_path.is_absolute() and report_path.is_file() and not report_path.is_symlink(),
         'independent report unavailable')
    report_hash = digest(report_path)
    need(review.get('report_sha256') == report_hash, 'review report changed')
    need(report_path.stat().st_size <= 1048576, 'review report too large')
    report = read_json(report_path)
    need(isinstance(report, dict) and report.get('verdict') == 'APPROVED_INDEPENDENT' and
         report.get('reviewer') == identity and report.get('input_manifest_sha256') == manifest_hash and
         report.get('run') == config['cells'][0]['run'] and report.get('completed_utc') == reviewed_at,
         'independent report verdict or reviewer/packet/run contradicts receipt')
    item = {'schema': 'wp4-dec-api-registration/1', 'manifest_sha256': manifest_hash,
            'run': config['cells'][0]['run'], 'cell': config['cells'][0]['id'],
            'review_receipt_sha256': digest(review_path), 'review_report_sha256': report_hash,
            'reviewer': identity, 'operator': operator, 'review_completed_utc': reviewed_at,
            'source_head': config['helper_source_head'], 'qemu_sha256': config['qemu_sha256'],
            'plugin_sha256': config['inputs']['probe.dylib'],
            'rom_sha256': config['inputs']['fixture.rom']}
    return 'WP4-DEC-API-REGISTRATION-V1\n' + json.dumps(item, sort_keys=True, separators=(',', ':')) + '\n\n' + (Path(packet)/'prereg.md').read_text()

def registration_repo(source_root=None):
    """The owner/name whose issue holds registrations; see REPO_ENV above."""
    import os
    import subprocess
    explicit = os.environ.get(REPO_ENV, '').strip()
    if explicit:
        need(_REPO_NAME.match(explicit), REPO_ENV + '=' + repr(explicit) + ' is not a GitHub owner/name')
        return explicit
    root = Path(source_root) if source_root else Path(__file__).resolve().parents[3]
    try:
        proc = subprocess.run(['/usr/bin/git', '-C', str(root), 'config', '--get', 'remote.origin.url'],
                              capture_output=True, text=True, timeout=15, env=gh_environment())
        origin = proc.stdout.strip() if proc.returncode == 0 else ''
    except (OSError, subprocess.SubprocessError):
        origin = ''
    match = _GITHUB_ORIGIN.match(origin)
    need(match is not None and _REPO_NAME.match(match.group(1)),
         'registration repository unknown: ' + str(root) + ' has no GitHub origin remote' +
         (' (origin=' + origin + ')' if origin else '') + '; set ' + REPO_ENV + '=owner/name')
    return match.group(1)

def registration_issue():
    """NS_ADMISSION_ISSUE when set (a positive integer), else REGISTRATION_ISSUE."""
    import os
    raw = os.environ.get(ISSUE_ENV, '').strip()
    if not raw:
        return REGISTRATION_ISSUE
    need(re.fullmatch(r'[1-9][0-9]{0,9}', raw) is not None,
         ISSUE_ENV + '=' + repr(raw) + ' is not a positive issue number')
    return int(raw)

def registration_target(source_root=None):
    """Resolve {'repo','issue'} once; the runner records the result for the admitted re-exec."""
    return {'repo': registration_repo(source_root), 'issue': registration_issue()}

def checked_target(target):
    """A recorded target must have exactly the resolved shape; anything else refuses."""
    need(isinstance(target, dict) and set(target) == {'repo', 'issue'} and
         isinstance(target['repo'], str) and _REPO_NAME.match(target['repo']) is not None and
         type(target['issue']) is int and target['issue'] > 0,
         'recorded registration target invalid')
    return {'repo': target['repo'], 'issue': target['issue']}

def registration_url(repo, issue=REGISTRATION_ISSUE):
    """Pattern for a comment on `repo` issue `issue`; group 1 is the comment id."""
    return re.compile(r'https://github\.com/' + re.escape(repo) + '/issues/' + str(int(issue)) +
                      r'#issuecomment-([1-9][0-9]*)\Z')

def trusted_gh():
    import os
    need(TRUSTED_GH.is_file() and not TRUSTED_GH.is_symlink() and
         os.access(TRUSTED_GH, os.R_OK | os.X_OK) and
         digest(TRUSTED_GH) == TRUSTED_GH_SHA256, 'trusted gh executable mismatch')
    return TRUSTED_GH

def gh_environment():
    # The packet and parent shell do not select gh host/config, proxy, custom
    # CA or a dynamic loader. The local account's normal gh configuration,
    # keychain and OS TLS store remain trusted within this cooperative host.
    import os
    import pwd
    return {'HOME': pwd.getpwuid(os.getuid()).pw_dir, 'PATH': '/usr/bin:/bin',
            'LC_ALL': 'C', 'GH_PROMPT_DISABLED': '1'}

def fetch_registration(config, release, expected_body, target=None):
    """Read the real issue comment; a URL-shaped local field is not proof."""
    import subprocess
    gh = trusted_gh()
    target = checked_target(target) if target is not None else registration_target(config.get('source_root'))
    repo, issue = target['repo'], target['issue']
    match = registration_url(repo, issue).fullmatch(release['public_registration_url'])
    need(match is not None, 'invalid registration URL (expected a comment on ' + repo + ' issue ' +
         str(issue) + ')')
    comment_id = match.group(1)
    def api(endpoint):
        # Fail soft but closed: an unreachable or unauthorised API is a clear
        # refusal naming the repository and the remedy, never a traceback and
        # never an admission. WHY (plain): a public checkout cannot read the
        # private archive, and the operator must be told why rather than guess.
        try:
            proc = subprocess.run([str(gh), 'api', '--hostname', 'github.com', endpoint], capture_output=True, text=True, timeout=15, check=True, env=gh_environment())
            return json.loads(proc.stdout)
        except subprocess.CalledProcessError as error:
            detail = ((error.stderr or '').strip().splitlines() or ['exit ' + str(error.returncode)])[-1]
        except subprocess.TimeoutExpired:
            detail = 'timed out after 15 s'
        except OSError as error:
            detail = str(error)
        except ValueError:
            detail = 'reply was not JSON'
        raise ValueError('registration check unavailable: GitHub API ' + endpoint + ' for ' + repo +
                         ' is unreachable or unauthorised (' + detail + '). Check `gh auth status` '
                         'and network access, or set ' + REPO_ENV + '=owner/name to the repository '
                         'that holds the registration. Admission refused.')
    comment = api('repos/' + repo + '/issues/comments/' + comment_id)
    user = api('user')
    need(comment.get('id') == int(comment_id) and comment.get('html_url') == release['public_registration_url'] and
         comment.get('issue_url') == 'https://api.github.com/repos/' + repo + '/issues/' + str(issue),
         'registration identity mismatch')
    need(comment.get('body') == expected_body, 'registration body does not bind exact packet/review')
    created = comment.get('created_at')
    need(isinstance(created, str) and re.fullmatch(r'[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z', created) and
         created == comment.get('updated_at'), 'registration edited or timestamp unavailable')
    need(created >= json.loads(expected_body.splitlines()[1])['review_completed_utc'],
         'registration predates independent review')
    need(user.get('login') and (comment.get('user') or {}).get('login') == user['login'], 'registration author differs from authenticated operator')
    return comment

def claim_token(root, run, packet, manifest_hash, target=None):
    """Atomic one-use claim for cooperative operators on this one host only.

    The registry must persist and be owned by the current account. Filesystem
    access by the same user is trusted; this is not cross-host or tamper-proof.
    Any write failure leaves a consumed claim rather than granting a retry.
    """
    import os
    import stat
    # Validate before the exclusive create: a malformed target must not spend the token.
    target = checked_target(target) if target is not None else None
    root = Path(root)
    # Require the known parent, and sync the directory entry for the registry
    # itself before a claim. Unsupported directory fsync refuses the attempt.
    need(root.parent.is_dir(), 'token registry parent missing')
    root.mkdir(mode=0o700, exist_ok=True)
    info = root.lstat()
    need(stat.S_ISDIR(info.st_mode) and info.st_uid == os.getuid() and
         stat.S_IMODE(info.st_mode) == 0o700, 'token registry ownership/mode')
    dirflags = os.O_RDONLY | getattr(os, 'O_DIRECTORY', 0) | getattr(os, 'O_NOFOLLOW', 0)
    parent = os.open(root.parent, dirflags)
    try:
        os.fsync(parent)
    finally:
        os.close(parent)
    flags = os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, 'O_NOFOLLOW', 0)
    directory = os.open(root, dirflags)
    try:
        # Detect unsupported directory sync before consuming a token.
        os.fsync(directory)
        fd = os.open(run + '.json', flags, 0o600, dir_fd=directory)
        with os.fdopen(fd, 'w') as f:
            json.dump({'run':run,'packet':str(Path(packet).resolve()),'manifest_sha256':manifest_hash,
                       **({'registration_target':target} if target is not None else {}),
                       'pid':os.getpid()},f,sort_keys=True)
            f.write('\n');f.flush();os.fsync(f.fileno())
        # Persist the exclusive name, not just its contents, before any guest.
        # On failure the claim is retained and the caller must refuse.
        os.fsync(directory)
    finally:
        os.close(directory)
