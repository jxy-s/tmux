"""Choose regress scripts for CI and judge a win32-run.sh run.

python win32-gate.py list <skips>
    Print the scripts to run: every regress/*.sh except win32-*.sh and the
    verified skips. regress/ is the current directory's, the tree under
    test, not this file's: CI runs the gate from a separate checkout.
python win32-gate.py check <run-output> <skips> <results> [<baseline> [<upstream>]]
    Write <results>, one "script: status" line per script, and the scripts
    that regressed to <results>.regressions; print a Markdown summary; and
    exit 1 if a script fails that did not fail in <baseline>
    (the results of the last promoted run) nor in <upstream> (the upstream
    commit's results from the same run, on Unix; it must exist). A missing
    baseline counts as one where everything passed, unless
    WIN32_GATE_BOOTSTRAP=1 asks for this run to become the first baseline.
    A script's last line wins (a rerun alone), and exit 101 is the image
    scripts' skip for a server without images.
"""
import os
import re
import sys

REGRESS = 'regress'


def read_status(path):
    status = {}
    for line in open(path, encoding='utf-8', errors='replace'):
        m = re.match(r'^(\S+\.sh): (.*)$', line.strip())
        if m:
            status[m.group(1)] = m.group(2)
    return status


def scripts():
    return sorted(f for f in os.listdir(REGRESS)
                  if f.endswith('.sh') and not f.startswith('win32-'))


def run_results(path):
    results = {}
    for line in open(path, encoding='utf-8', errors='replace'):
        line = line.replace('\0', '').strip()
        m = re.match(r'^(\S+\.sh): (pass|fail \((\d+)\))', line)
        if not m:
            continue
        if m.group(2) == 'pass':
            results[m.group(1)] = 'pass'
        elif m.group(3) == '101':
            results[m.group(1)] = 'skip (not built: images)'
        else:
            results[m.group(1)] = m.group(2)
    return results


def check(out, skipfile, resultfile, basefile, upfile):
    skips = read_status(skipfile)
    results = run_results(out)
    baseline = read_status(basefile) if basefile else None
    upstream = read_status(upfile) if upfile else {}
    status = {}
    for s in scripts():
        if s in skips:
            status[s] = skips[s]
        else:
            status[s] = results.get(s, 'fail (not run)')
    with open(resultfile, 'w', encoding='utf-8', newline='\n') as f:
        for s in sorted(status):
            f.write('%s: %s\n' % (s, status[s]))

    failed = sorted(s for s in status if status[s].startswith('fail'))
    if baseline is None:
        regressed = []
    else:
        regressed = [s for s in failed
                     if not baseline.get(s, '').startswith('fail') and
                     not upstream.get(s, '').startswith('fail')]
    also_upstream = sorted(s for s in failed
                           if upstream.get(s, '').startswith('fail'))
    with open(resultfile + '.regressions', 'w', encoding='utf-8',
              newline='\n') as f:
        f.write(''.join(s + '\n' for s in regressed))
    fixed = [] if baseline is None else sorted(
        s for s in status if status[s] == 'pass' and
        baseline.get(s, '').startswith('fail'))

    count = {}
    for v in status.values():
        k = v.split(' ')[0]
        count[k] = count.get(k, 0) + 1
    print('## Regress\n')
    print('- ' + ', '.join('%s %d' % kv for kv in sorted(count.items())))
    if baseline is None:
        print('- no baseline: this run becomes the baseline')
    print('- regressions: %d' % len(regressed))
    for title, names in (('Regressions', regressed), ('Failing', failed),
                         ('Failing upstream too', also_upstream),
                         ('Fixed since the baseline', fixed)):
        if names:
            print('\n### %s\n' % title)
            for s in names:
                print('- `%s`: %s' % (s, status[s]))
    return 1 if regressed else 0


def main():
    # The shell's $(...) strips only \n, so no CRLF on Windows.
    sys.stdout.reconfigure(newline='\n')
    if len(sys.argv) == 3 and sys.argv[1] == 'list':
        skips = read_status(sys.argv[2])
        print('\n'.join(s for s in scripts() if s not in skips))
        return 0
    if len(sys.argv) in (5, 6, 7) and sys.argv[1] == 'check':
        base = sys.argv[5] if len(sys.argv) >= 6 else None
        up = sys.argv[6] if len(sys.argv) == 7 else None
        if base is not None and not os.path.exists(base):
            if os.environ.get('WIN32_GATE_BOOTSTRAP') == '1':
                base = None
            else:
                base = os.devnull
        return check(sys.argv[2], sys.argv[3], sys.argv[4], base, up)
    print(__doc__, file=sys.stderr)
    return 2


sys.exit(main())
