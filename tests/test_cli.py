"""The fixer commands as a hotkey or a script runs them.

Each test runs the built binary in a temporary home with stand-ins for the
desktop's programs first on PATH (hyprctl, wl-copy, wl-paste, secret-tool,
omarchy-notification-send) and a local HTTP server in place of Gemini. The
stand-ins keep their state in files and log every argument list they get, so a
test can check both what happened and that no private text ever travelled in a
command line. Standard library only; nothing touches the real clipboard, the
real keyring or the network beyond 127.0.0.1.
"""

import http.server
import json
import os
import pty
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXER = os.environ.get('FIXER') or os.path.join(REPO, 'build', 'fixer')
# The real window program, when this build has one (-DFIXER_WINDOW=OFF has none).
WINDOW = os.environ.get('FIXER_WINDOW_PROGRAM') or os.path.join(os.path.dirname(FIXER), 'fixer-window')

WINDOW_ADDRESS = '0x55e428008a70'
SELECTION = 'Ths sentense has meny erors in it.'
ANSWER = 'fixed text'
PREVIOUS_CLIPBOARD = 'what the user had copied before'
API_KEY = 'AIzaTestKey-0123456789abcdefXYZ'
BUSY_SENTENCE = 'Another run is in progress.'
COMMAND_WORDS = ['run', 'retry', 'cancel', 'last', 'history', 'actions', 'key', 'binds', 'doctor', 'config',
                 'help', 'open']
SLOW_SECONDS = 20


# ---- The fake Gemini server ----------------------------------------------------

def generate_answer(text, finish_reason='STOP'):
    return {'candidates': [{'content': {'parts': [{'text': text}], 'role': 'model'},
                            'finishReason': finish_reason}]}


class FakeGemini:
    """What the server answers and what it was asked, shared with its handler threads."""

    def __init__(self):
        self.lock = threading.Lock()
        self.release = threading.Event()
        self.reset()

    def reset(self):
        with self.lock:
            # Wakes handlers still waiting from a previous test before the
            # next one starts with a fresh event.
            self.release.set()
            self.release = threading.Event()
            self.requests = []
            self.status = 200
            self.body = generate_answer(ANSWER)
            self.delay = 0

    def answer_with(self, body=None, status=200, delay=0):
        with self.lock:
            self.body = generate_answer(ANSWER) if body is None else body
            self.status = status
            self.delay = delay

    def record(self, method, path, headers, body):
        with self.lock:
            self.requests.append({'method': method, 'path': path,
                                  'key': headers.get('x-goog-api-key'), 'body': body})

    def generate_requests(self):
        with self.lock:
            return [r for r in self.requests if r['path'].endswith(':generateContent')]

    def current(self):
        with self.lock:
            return self.status, self.body, self.delay, self.release


class GeminiHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format, *args):  # noqa: A002 - the base class names it so
        pass

    def do_POST(self):
        length = int(self.headers.get('Content-Length') or 0)
        body = self.rfile.read(length).decode('utf-8', 'replace')
        gemini = self.server.gemini
        gemini.record('POST', self.path, self.headers, body)
        status, answer, delay, release = gemini.current()
        if delay:
            release.wait(delay)
        self.reply(status, answer)

    def do_GET(self):
        gemini = self.server.gemini
        gemini.record('GET', self.path, self.headers, '')
        if self.path.startswith('/v1beta/models'):
            self.reply(200, {'models': [{'name': 'models/gemini-3.6-flash'}, {'name': 'models/gemini-3.6-pro'}]})
        else:
            self.reply(404, {'error': {'code': 404, 'message': 'Not found'}})

    def reply(self, status, payload):
        data = json.dumps(payload).encode()
        try:
            self.send_response(status)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            # A cancelled run hangs up while the answer is still delayed.
            pass


# ---- The stand-in tools ----------------------------------------------------------

PRELUDE = '''#!@PYTHON@ -S
import json, os, re, sys
ROOT = @ROOT@
TOOL = @TOOL@

def path(name):
    return os.path.join(ROOT, name)

def read(name, default=None):
    try:
        with open(path(name), 'rb') as handle:
            return handle.read()
    except FileNotFoundError:
        return default

def write(name, data):
    temporary = path(name) + '.tmp.%d' % os.getpid()
    with open(temporary, 'wb') as handle:
        handle.write(data)
    os.replace(temporary, path(name))

def remove(name):
    try:
        os.remove(path(name))
    except FileNotFoundError:
        pass

def answer(text, code=0):
    sys.stdout.write(text + '\\n')
    sys.exit(code)

args = sys.argv[1:]
with open(path('calls.log'), 'a') as log:
    log.write(json.dumps({'tool': TOOL, 'args': args}) + '\\n')
'''

HYPRCTL = '''
NO_DISPATCHER = 'error: expected a dispatcher, the expression returned nothing'
if args[:2] == ['activewindow', '-j']:
    address = read('address', b'').decode().strip()
    if not address:
        answer('{}')
    answer(json.dumps({'address': address, 'class': read('class', b'firefox').decode().strip(),
                       'title': 'A page title', 'tags': json.loads(read('tags', b'[]'))}))
if args[:2] == ['devices', '-j']:
    answer(json.dumps({'mice': [], 'keyboards': [{
        'address': '0x1', 'name': 'at-translated-set-2-keyboard', 'rules': '', 'model': '',
        'layout': 'us,ru', 'variant': '', 'options': 'grp:alt_shift_toggle', 'main': True}]}))
if args[:2] == ['version', '-j']:
    answer(json.dumps({'version': '0.56.2'}))
if args[:2] == ['clients', '-j']:
    answer(read('clients', b'[]').decode())
if args[:1] == ['dispatch']:
    expression = args[1] if len(args) > 1 else ''
    if expression == '(function() return nil end)()':
        answer(NO_DISPATCHER, 7)
    if expression.startswith('hl.dsp.focus(') and read('focus.fails') is not None:
        answer('error: no such window', 7)
    check = re.search(r'tostring[(]w[.]address[)] == "([^"]*)"', expression)
    if check and check.group(1) != read('address', b'').decode().strip():
        answer(NO_DISPATCHER, 7)
    key = re.search(r'key = "code:([0-9]+)", state = "(down|up)"', expression)
    if key and key.group(2) == 'down':
        if key.group(1) == '54' and read('selection') is not None:
            write('clipboard', read('selection'))
            remove('clipboard.sensitive')
        if key.group(1) == '55' and read('clipboard') is not None:
            write('pasted', read('clipboard'))
    answer('ok')
answer('error: unknown request', 1)
'''

WL_COPY = '''
if '--help' in args:
    answer('Usage: wl-copy [options] text...\\n  -o, --paste-once\\n  -c, --clear\\n      --sensitive\\n')
if '--clear' in args:
    remove('clipboard')
    remove('clipboard.sensitive')
    sys.exit(0)
write('clipboard', sys.stdin.buffer.read())
if '--sensitive' in args:
    write('clipboard.sensitive', b'1')
else:
    remove('clipboard.sensitive')
'''

WL_PASTE = '''
def nothing():
    sys.stderr.write('Nothing is copied\\n')
    sys.exit(1)
if '--primary' in args:
    nothing()
data = read('clipboard')
if data is None:
    nothing()
if '--list-types' in args:
    answer('text/plain;charset=utf-8\\ntext/plain\\nUTF8_STRING')
sys.stdout.buffer.write(data)
'''

SECRET_TOOL = '''
if read('keyring.broken') is not None:
    sys.stderr.write('Cannot autolaunch D-Bus without X11 $DISPLAY\\n')
    sys.exit(1)
command = args[0] if args else ''
if command == 'lookup':
    stored = read('keyring')
    if stored is None:
        sys.exit(1)
    sys.stdout.buffer.write(stored)
    sys.exit(0)
if command == 'store':
    descriptor = os.open(path('keyring'), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    os.write(descriptor, sys.stdin.buffer.read())
    os.close(descriptor)
    sys.exit(0)
if command == 'clear':
    remove('keyring')
    sys.exit(0)
sys.exit(2)
'''

NOTIFICATION_SEND = '''
answer('7')
'''

# Stands in for the window program: `fixer open` becomes it, so what it prints
# and how it exits is what the caller of `fixer open` sees.
WINDOW_PROGRAM = '''
answer('the window got: ' + ' '.join(args), 3 if '--fail' in args else 0)
'''

TOOLS = {
    'hyprctl': HYPRCTL,
    'wl-copy': WL_COPY,
    'wl-paste': WL_PASTE,
    'secret-tool': SECRET_TOOL,
    'omarchy-notification-send': NOTIFICATION_SEND,
}

MAC_ACTIONS = [
    {'id': '7B0E6C1A-3F52-4D8E-9A41-5C2D8E0F1B36', 'kind': 'text', 'name': 'Make formal',
     'shortcutName': 'A1', 'promptTemplate': 'Make this formal: {text}', 'modelName': 'models/gemini-3.6-flash',
     'outputMode': 'Replace', 'isEnabled': True, 'voiceActivationMode': 'toggle'},
    {'id': 'D1C7A710-0000-4000-8000-000000000001', 'kind': 'dictation', 'name': 'Dictation',
     'shortcutName': 'A2', 'promptTemplate': '{voice}', 'modelName': 'models/gemini-3.6-flash',
     'outputMode': 'Replace', 'isEnabled': True, 'voiceActivationMode': 'hold'},
    {'id': '0C9E3B9A-6A7B-4F00-8C1D-2B3A4C5D6E7F', 'kind': 'text', 'name': 'Voice note',
     'shortcutName': 'A3', 'promptTemplate': 'Clean up this note: {voice}', 'modelName': 'models/gemini-3.6-flash',
     'outputMode': 'Append', 'isEnabled': True, 'voiceActivationMode': 'toggle'},
    {'id': '5E6F7A8B-9C0D-4E1F-8A2B-3C4D5E6F7A8B', 'kind': 'text', 'name': 'Haiku',
     'shortcutName': 'A4', 'promptTemplate': 'Write a haiku about autumn.', 'modelName': 'models/gemini-3.6-flash',
     'outputMode': 'Append', 'isEnabled': True, 'voiceActivationMode': 'toggle'},
]


class FixerCommandTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not os.access(FIXER, os.X_OK):
            raise RuntimeError('The fixer binary was not found at %s; build it or set FIXER.' % FIXER)
        cls.gemini = FakeGemini()
        cls.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), GeminiHandler)
        cls.server.daemon_threads = True
        cls.server.gemini = cls.gemini
        cls.server_thread = threading.Thread(target=cls.server.serve_forever, daemon=True)
        cls.server_thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.gemini.reset()
        cls.server.shutdown()
        cls.server.server_close()

    def setUp(self):
        self.gemini.reset()
        self.root = tempfile.mkdtemp(prefix='fixer-cli-')
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.home = self.make_dir('home')
        self.config_home = self.make_dir('config')
        self.state_home = self.make_dir('state')
        self.runtime_home = self.make_dir('runtime')
        os.chmod(self.runtime_home, 0o700)
        self.tools = self.make_dir('tools')
        self.fake = self.make_dir('fake')
        self.write_tools()

        env = dict(os.environ)
        for name in ('DISPLAY', 'WAYLAND_DISPLAY', 'GEMINI_API_KEY', 'OMARCHY_PATH', 'VISUAL', 'EDITOR',
                     'FIXER_DEBUG', 'XDG_CURRENT_DESKTOP', 'http_proxy', 'https_proxy', 'all_proxy',
                     'HTTP_PROXY', 'HTTPS_PROXY', 'ALL_PROXY'):
            env.pop(name, None)
        env.update({
            'HOME': self.home,
            'XDG_CONFIG_HOME': self.config_home,
            'XDG_STATE_HOME': self.state_home,
            'XDG_RUNTIME_DIR': self.runtime_home,
            'XDG_CACHE_HOME': os.path.join(self.root, 'cache'),
            'PATH': self.tools + os.pathsep + '/usr/bin:/bin',
            'HYPRLAND_INSTANCE_SIGNATURE': 'fake-instance-signature',
            'FIXER_GEMINI_BASE_URL': 'http://127.0.0.1:%d' % self.server.server_address[1],
            'LANG': 'C.UTF-8',
            'no_proxy': '127.0.0.1,localhost',
            # A name that leads nowhere: this copy of Fixer has no window,
            # whatever the build tree holds. install_window() gives it one.
            'FIXER_WINDOW': os.path.join(self.tools, 'no-window-program'),
        })
        self.env = env
        self.outputs = []

        self.set_fake('address', WINDOW_ADDRESS)
        self.set_fake('class', 'firefox')
        self.set_fake('clipboard', PREVIOUS_CLIPBOARD)
        self.set_fake('selection', SELECTION)

    def tearDown(self):
        # Lets a handler that still holds a delayed answer finish at once.
        self.gemini.reset()

    # ---- Helpers ----------------------------------------------------------------

    def make_dir(self, name):
        path = os.path.join(self.root, name)
        os.makedirs(path)
        return path

    def write_tools(self):
        for name, body in TOOLS.items():
            prelude = (PRELUDE.replace('@PYTHON@', sys.executable)
                       .replace('@ROOT@', repr(self.fake)).replace('@TOOL@', repr(name)))
            path = os.path.join(self.tools, name)
            with open(path, 'w') as handle:
                handle.write(prelude + body)
            os.chmod(path, 0o755)

    def install_window(self):
        prelude = (PRELUDE.replace('@PYTHON@', sys.executable)
                   .replace('@ROOT@', repr(self.fake)).replace('@TOOL@', repr('fixer-window')))
        path = os.path.join(self.tools, 'fixer-window')
        with open(path, 'w') as handle:
            handle.write(prelude + WINDOW_PROGRAM)
        os.chmod(path, 0o755)
        self.env['FIXER_WINDOW'] = path

    def use_real_window(self):
        if not os.access(WINDOW, os.X_OK):
            self.skipTest('this build has no window program')
        self.env['FIXER_WINDOW'] = WINDOW
        # No desktop here: whatever the window draws, it draws in memory.
        self.env['QT_QPA_PLATFORM'] = 'offscreen'

    def config_dir(self):
        return os.path.join(self.config_home, 'fixer')

    def write_config_file(self, name, text):
        path = os.path.join(self.config_dir(), name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as handle:
            handle.write(text)

    def set_fake(self, name, text):
        with open(os.path.join(self.fake, name), 'w') as handle:
            handle.write(text)

    def fake_file(self, name):
        try:
            with open(os.path.join(self.fake, name)) as handle:
                return handle.read()
        except FileNotFoundError:
            return None

    def remove_fake(self, name):
        try:
            os.remove(os.path.join(self.fake, name))
        except FileNotFoundError:
            pass

    def fixer(self, *args, stdin='', env=None):
        result = subprocess.run([FIXER, *args], input=stdin, capture_output=True, text=True,
                                env=env or self.env, timeout=60)
        self.outputs += [result.stdout, result.stderr]
        return result

    def start(self, *args):
        return subprocess.Popen([FIXER, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True, env=self.env)

    def finish(self, process):
        stdout, stderr = process.communicate(timeout=60)
        self.outputs += [stdout, stderr]
        return process.returncode, stdout, stderr

    def calls(self, tool=None):
        try:
            with open(os.path.join(self.fake, 'calls.log')) as handle:
                entries = [json.loads(line) for line in handle if line.strip()]
        except FileNotFoundError:
            return []
        return [entry for entry in entries if tool is None or entry['tool'] == tool]

    def logged_arguments(self):
        return '\n'.join(argument for entry in self.calls() for argument in entry['args'])

    def assert_not_in_arguments(self, *texts):
        arguments = self.logged_arguments()
        for text in texts:
            self.assertNotIn(text, arguments)

    def wait_for(self, condition, what, timeout=15):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if condition():
                return
            time.sleep(0.02)
        self.fail('Timed out waiting for ' + what)

    def history_dir(self):
        return os.path.join(self.state_home, 'fixer', 'history')

    def history_entries(self):
        directory = self.history_dir()
        if not os.path.isdir(directory):
            return []
        entries = []
        for name in sorted(os.listdir(directory)):
            with open(os.path.join(directory, name)) as handle:
                entries.append(json.load(handle))
        return entries

    def store_key(self):
        self.set_fake('keyring', API_KEY)

    def assert_ok(self, result):
        self.assertEqual(result.returncode, 0, 'stdout: %r stderr: %r' % (result.stdout, result.stderr))

    def assert_sentence_failure(self, result, fragment=None):
        self.assertEqual(result.returncode, 1, 'stdout: %r stderr: %r' % (result.stdout, result.stderr))
        line = result.stderr.strip()
        self.assertTrue(line.endswith('.'), line)
        self.assertNotIn('error:', line.lower())
        if fragment:
            self.assertIn(fragment, line)

    # ---- Help and version ---------------------------------------------------------

    def test_bare_fixer_prints_the_same_help_as_fixer_help(self):
        bare = self.fixer()
        helped = self.fixer('help')
        self.assert_ok(bare)
        self.assert_ok(helped)
        self.assertEqual(bare.stdout, helped.stdout)
        self.assertTrue(bare.stdout.startswith('Usage: fixer <command> [options]\n\n'))
        for word in COMMAND_WORDS:
            self.assertRegex(bare.stdout, r'(?m)^  %s\b' % re.escape(word))

    def test_help_with_a_command_shows_that_commands_options(self):
        result = self.fixer('help', 'run')
        self.assert_ok(result)
        self.assertIn('--json', result.stdout)
        self.assertIn('--quiet', result.stdout)
        self.assertIn('<action>', result.stdout)

    def test_version_prints_the_name_and_a_version(self):
        result = self.fixer('--version')
        self.assert_ok(result)
        self.assertRegex(result.stdout, r'^fixer \S+\n$')

    def test_an_unknown_command_fails_with_a_sentence(self):
        result = self.fixer('frobnicate')
        self.assert_sentence_failure(result, 'frobnicate')
        self.assertEqual(result.stdout, '')

    def test_an_unknown_subcommand_names_the_valid_forms(self):
        self.assert_sentence_failure(self.fixer('actions', 'bogus'), 'fixer actions new <name>')
        self.assert_sentence_failure(self.fixer('key', 'bogus'), 'fixer key set')
        self.assert_sentence_failure(self.fixer('history', 'bogus'), 'fixer history clear')
        self.assert_sentence_failure(self.fixer('key'), 'fixer key check')

    # ---- Doctor and key -------------------------------------------------------------

    def test_doctor_reports_a_problem_before_a_key_is_stored_and_ok_after(self):
        before = self.fixer('doctor', '--json')
        self.assertEqual(before.returncode, 1, before.stderr)
        report = json.loads(before.stdout)
        self.assertFalse(report['ok'])
        levels = {check['id']: check['level'] for check in report['checks']}
        self.assertEqual(levels['key'], 'problem')
        self.assertEqual(levels['compositor'], 'ok')
        self.assertEqual(levels['clipboard'], 'ok')
        self.assertEqual(levels['session'], 'ok')

        self.assert_ok(self.fixer('key', 'set', stdin=API_KEY + '\n'))
        after = self.fixer('doctor', '--json')
        self.assert_ok(after)
        report = json.loads(after.stdout)
        self.assertTrue(report['ok'])
        self.assertEqual({check['id']: check['level'] for check in report['checks']}['key'], 'ok')

        # Read-only: no key was pressed and the clipboard was never written.
        self.assertNotIn('send_key_state', self.logged_arguments())
        self.assertEqual([c['args'] for c in self.calls('wl-copy')], [['--help'], ['--help']])
        self.assertEqual(self.fake_file('clipboard'), PREVIOUS_CLIPBOARD)
        self.assertFalse(os.path.exists(os.path.join(self.config_home, 'fixer')))

    def test_doctor_prints_one_line_per_check(self):
        result = self.fixer('doctor')
        self.assertEqual(result.returncode, 1)
        self.assertRegex(result.stdout, r'(?m)^problem\s+key\s+No Gemini API key is set\.$')
        self.assertIn('Fix the problems above', result.stdout)

    def test_key_set_reads_stdin_and_the_key_never_appears_in_arguments_or_output(self):
        result = self.fixer('key', 'set', stdin='  ' + API_KEY + '\n\n')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'Stored the Gemini key in the keyring.\n')
        self.assertEqual(self.fake_file('keyring'), API_KEY)
        stores = [c['args'] for c in self.calls('secret-tool') if c['args'][:1] == ['store']]
        self.assertEqual(len(stores), 1)

        self.assert_ok(self.fixer('key', 'check'))
        self.fixer('doctor')
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.assert_not_in_arguments(API_KEY)
        for output in self.outputs:
            self.assertNotIn(API_KEY, output)
        # Nothing Fixer wrote holds the key either.
        for top in (self.config_home, self.state_home, self.runtime_home):
            for folder, _, names in os.walk(top):
                for name in names:
                    with open(os.path.join(folder, name), 'rb') as handle:
                        self.assertNotIn(API_KEY.encode(), handle.read(), name)

    def test_key_set_refuses_a_key_on_the_command_line(self):
        result = self.fixer('key', 'set', API_KEY)
        self.assert_sentence_failure(result)
        self.assertEqual(result.stderr, 'The key is read from standard input, never from the command line.\n')
        self.assertNotIn(API_KEY, result.stderr + result.stdout)
        self.assertEqual(self.calls('secret-tool'), [])

    def test_key_set_with_empty_input_fails(self):
        self.assert_sentence_failure(self.fixer('key', 'set', stdin='\n'))
        self.assertIsNone(self.fake_file('keyring'))

    def test_key_check_sends_the_stored_key_in_the_header(self):
        self.store_key()
        result = self.fixer('key', 'check')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'The key works: 2 models are available (key from the keyring).\n')
        requests = self.gemini.requests
        self.assertEqual(len(requests), 1)
        self.assertEqual(requests[0]['method'], 'GET')
        self.assertTrue(requests[0]['path'].startswith('/v1beta/models'))
        self.assertNotIn(API_KEY, requests[0]['path'])
        self.assertEqual(requests[0]['key'], API_KEY)

        as_json = self.fixer('key', 'check', '--json')
        self.assert_ok(as_json)
        self.assertEqual(json.loads(as_json.stdout), {'ok': True, 'source': 'keyring', 'models': 2})

    def test_key_check_prefers_the_environment_and_asks_no_keyring(self):
        env = dict(self.env, GEMINI_API_KEY=API_KEY)
        result = self.fixer('key', 'check', '--json', env=env)
        self.assert_ok(result)
        self.assertEqual(json.loads(result.stdout)['source'], 'environment')
        self.assertEqual(self.calls('secret-tool'), [])
        self.assertEqual(self.gemini.requests[0]['key'], API_KEY)

    def test_key_check_without_a_key_fails_with_its_message(self):
        result = self.fixer('key', 'check')
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, 'No Gemini API key is set. Run fixer key set.\n')
        self.assertEqual(self.gemini.requests, [])

    def test_key_check_reports_a_keyring_error(self):
        self.set_fake('keyring.broken', '1')
        result = self.fixer('key', 'check')
        self.assert_sentence_failure(result, 'could not read the Gemini API key from the keyring')

    def test_key_clear_removes_the_key(self):
        self.store_key()
        result = self.fixer('key', 'clear')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'Removed the Gemini key from the keyring.\n')
        self.assertIsNone(self.fake_file('keyring'))

    # ---- Actions ---------------------------------------------------------------------

    def actions_dir(self):
        return os.path.join(self.config_home, 'fixer', 'actions')

    def test_actions_first_run_creates_fix_grammar(self):
        result = self.fixer('actions')
        self.assert_ok(result)
        self.assertTrue(os.path.isfile(os.path.join(self.actions_dir(), 'fix-grammar.txt')))
        self.assertRegex(result.stdout, r'^fix-grammar  on  replace  default  Fix grammar\n$')

    def test_actions_json_lists_actions_and_problems_and_still_succeeds(self):
        self.assert_ok(self.fixer('actions'))
        with open(os.path.join(self.actions_dir(), 'broken.txt'), 'w') as handle:
            handle.write('---\nname: Broken\noutput: sideways\n---\nDo something: {text}\n')
        result = self.fixer('actions', '--json')
        self.assert_ok(result)
        listing = json.loads(result.stdout)
        self.assertEqual(listing['directory'], self.actions_dir())
        self.assertEqual(listing['actions'], [{'file': 'fix-grammar', 'name': 'Fix grammar', 'output': 'replace',
                                               'model': None, 'enabled': True, 'usesSelection': True}])
        self.assertEqual(len(listing['problems']), 1)
        self.assertEqual(listing['problems'][0]['file'], 'broken.txt')
        self.assertEqual(listing['problems'][0]['line'], 3)

        plain = self.fixer('actions')
        self.assert_ok(plain)
        self.assertRegex(plain.stderr, r'^broken\.txt, line 3: .+\n$')

    def test_actions_shows_an_odd_file_name_bounded_and_on_one_line(self):
        # A file's name is whatever the folder holds: a line break and an
        # escape sequence in it must not forge a line or paint the terminal.
        self.assert_ok(self.fixer('actions'))
        name = 'bad\n\x1b[31mforged line ' + 'n' * 150 + '.txt'
        with open(os.path.join(self.actions_dir(), name), 'w') as handle:
            handle.write('Do something: {text}\n')
        plain = self.fixer('actions')
        self.assert_ok(plain)
        self.assertNotIn('\x1b', plain.stdout + plain.stderr)
        lines = plain.stderr.splitlines()
        self.assertEqual(len(lines), 1, plain.stderr)
        self.assertTrue(lines[0].startswith('bad'), lines[0])
        self.assertIn('is not a usable action name', lines[0])
        self.assertNotIn('n' * 100, lines[0])
        self.assertLess(len(lines[0]), 300)
        self.assertRegex(plain.stdout, r'^fix-grammar  on  replace  default  Fix grammar\n$')
        # --json carries the name as it is; JSON does the escaping there.
        as_json = self.fixer('actions', '--json')
        self.assert_ok(as_json)
        self.assertNotIn('\x1b', as_json.stdout)
        self.assertEqual(json.loads(as_json.stdout)['problems'][0]['file'], name)

    def test_actions_new_writes_a_template(self):
        result = self.fixer('actions', 'new', 'tidy-up')
        self.assert_ok(result)
        path = os.path.join(self.actions_dir(), 'tidy-up.txt')
        self.assertEqual(result.stdout, path + '\n')
        with open(path) as handle:
            text = handle.read()
        for line in ('name: tidy-up', 'output: replace', 'enabled: true', 'Fix grammar and phrasing: {text}'):
            self.assertIn(line + '\n', text)

        again = self.fixer('actions', 'new', 'tidy-up')
        self.assert_sentence_failure(again, 'already exists')

    def test_actions_new_with_an_unusable_name_suggests_a_slug(self):
        result = self.fixer('actions', 'new', 'Tidy Up!')
        self.assert_sentence_failure(result, 'tidy-up')
        self.assertFalse(os.path.exists(os.path.join(self.actions_dir(), 'Tidy Up!.txt')))
        self.assert_sentence_failure(self.fixer('actions', 'new'))

    def test_actions_starter_adds_the_starters_once(self):
        first = self.fixer('actions', 'starter')
        self.assert_ok(first)
        lines = first.stdout.splitlines()
        self.assertEqual(len(lines), 2)
        self.assertTrue(lines[0].startswith('Added: translate-english, summarize'), lines[0])
        self.assertEqual(lines[1], 'Already there: fix-grammar')

        second = self.fixer('actions', 'starter', '--json')
        self.assert_ok(second)
        report = json.loads(second.stdout)
        self.assertEqual(report['added'], [])
        self.assertEqual(len(report['existing']), 10)

    def test_actions_import_reports_each_group_and_export_writes_mac_json(self):
        source = os.path.join(self.root, 'mac.json')
        with open(source, 'w') as handle:
            json.dump(MAC_ACTIONS, handle)

        imported = self.fixer('actions', 'import', source)
        self.assert_ok(imported)
        groups = dict(line.split(': ', 1) for line in imported.stdout.splitlines())
        self.assertIn('make-formal', groups['Created'])
        self.assertIn('Dictation', groups['Skipped Dictation'])
        self.assertIn('Voice note', groups['Switched off because of {voice}'])
        self.assertIn('Haiku', groups['Behave differently here (no {text})'])

        again = self.fixer('actions', 'import', '-', stdin=json.dumps(MAC_ACTIONS))
        self.assert_ok(again)
        self.assertIn('Left alone (same id): ', again.stdout)

        updated = self.fixer('actions', 'import', source, '--update', '--json')
        self.assert_ok(updated)
        report = json.loads(updated.stdout)
        self.assertEqual(sorted(report), sorted(['created', 'updated', 'unchanged', 'skippedDictation',
                                                 'disabledVoice', 'withoutText', 'problems']))
        self.assertEqual(len(report['updated']), 3)
        self.assertEqual(report['created'], [])

        exported = self.fixer('actions', 'export')
        self.assert_ok(exported)
        array = json.loads(exported.stdout)
        names = sorted(item['name'] for item in array)
        # Only what was imported: an import creates no starter action first.
        self.assertEqual(names, ['Haiku', 'Make formal', 'Voice note'])
        for item in array:
            self.assertEqual(len(item), 9)
        formal = next(item for item in array if item['name'] == 'Make formal')
        self.assertEqual(formal['id'], MAC_ACTIONS[0]['id'])

        target = os.path.join(self.root, 'export.json')
        self.assert_ok(self.fixer('actions', 'export', target))
        with open(target) as handle:
            self.assertEqual(len(json.load(handle)), 3)
        self.assert_sentence_failure(self.fixer('actions', 'export', target), 'already exists')
        self.assert_ok(self.fixer('actions', 'export', target, '--force'))

    def test_actions_import_of_something_else_fails_and_writes_nothing(self):
        result = self.fixer('actions', 'import', '-', stdin='{"not": "an array"}')
        self.assert_sentence_failure(result)
        self.assertFalse(os.path.exists(self.actions_dir()))

    def test_actions_import_into_an_empty_folder_creates_no_starter_first(self):
        # The Mac's own "Fix grammar" becomes fix-grammar.txt. A starter created
        # first would take that name and push it to fix-grammar-2.txt.
        mac = [dict(MAC_ACTIONS[0], name='Fix grammar', promptTemplate='Fix it my way: {text}')]
        self.assert_ok(self.fixer('actions', 'import', '-', stdin=json.dumps(mac)))
        self.assertEqual(os.listdir(self.actions_dir()), ['fix-grammar.txt'])
        with open(os.path.join(self.actions_dir(), 'fix-grammar.txt')) as handle:
            self.assertIn('Fix it my way: {text}', handle.read())
        # The folder is no longer empty, so nothing adds a starter afterwards.
        self.assert_ok(self.fixer('actions'))
        self.assertEqual(os.listdir(self.actions_dir()), ['fix-grammar.txt'])

    def test_binds_prints_the_omarchy_line_for_fix_grammar(self):
        env = dict(self.env, OMARCHY_PATH=os.path.join(self.home, '.local/share/omarchy'))
        result = self.fixer('binds', env=env)
        self.assert_ok(result)
        self.assertIn('o.bind("SUPER + ALT + <KEY>", "Fixer: Fix grammar", "fixer run fix-grammar")\n',
                      result.stdout)
        self.assertIn('"fixer cancel"', result.stdout)

        as_json = self.fixer('binds', '--json', env=env)
        self.assert_ok(as_json)
        binds = json.loads(as_json.stdout)
        self.assertEqual(binds['style'], 'omarchy')
        self.assertEqual(len(binds['lines']), 2)

    # ---- Runs ------------------------------------------------------------------------

    def expected_prompt(self):
        return 'Fix grammar and make it sound simple and natural: %s. Return only the corrected text.' % SELECTION

    def test_run_pastes_the_answer_and_puts_the_clipboard_back(self):
        self.store_key()
        result = self.fixer('run', 'fix-grammar')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'Paste sent.\n')

        self.assertEqual(self.fake_file('pasted'), ANSWER)
        self.assertEqual(self.fake_file('clipboard'), PREVIOUS_CLIPBOARD)

        requests = self.gemini.generate_requests()
        self.assertEqual(len(requests), 1)
        self.assertEqual(requests[0]['path'], '/v1beta/models/gemini-3.6-flash:generateContent')
        self.assertEqual(requests[0]['key'], API_KEY)
        body = json.loads(requests[0]['body'])
        self.assertEqual(body['contents'][0]['parts'][0]['text'], self.expected_prompt())

        entries = self.history_entries()
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]['status'], 'succeeded')
        self.assertEqual(entries[0]['delivery'], 'pasteSent')
        self.assertEqual(entries[0]['sourceText'], SELECTION)
        self.assertEqual(entries[0]['result'], ANSWER)

        self.assert_not_in_arguments(SELECTION, ANSWER, 'sentense')
        notices = [c['args'] for c in self.calls('omarchy-notification-send')]
        self.assertTrue(any('Paste sent' in args for args in notices), notices)
        self.assertTrue(any(any('Google Gemini' in word for word in args) for args in notices), notices)
        self.assertTrue(os.path.exists(os.path.join(self.state_home, 'fixer', 'disclosed')))

    def test_run_quiet_shows_no_notification(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar', '--quiet'))
        self.assertEqual(self.calls('omarchy-notification-send'), [])
        self.assertEqual(self.fake_file('pasted'), ANSWER)

    def test_run_without_a_selection_exits_1_and_sends_nothing(self):
        self.store_key()
        self.remove_fake('selection')
        result = self.fixer('run', 'fix-grammar')
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, 'No text is selected.\n')
        self.assertEqual(self.gemini.requests, [])
        self.assertEqual(self.fake_file('clipboard'), PREVIOUS_CLIPBOARD)
        self.assertEqual(self.history_entries(), [])

    def test_run_without_an_action_name_fails(self):
        result = self.fixer('run')
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, 'Name an action: fixer run <action>. fixer actions lists them.\n')

    def test_run_of_a_missing_action_fails_with_a_sentence(self):
        self.store_key()
        result = self.fixer('run', 'no-such-action')
        self.assert_sentence_failure(result, 'no-such-action')
        self.assertEqual(self.gemini.requests, [])

    def test_run_json_prints_the_documented_object(self):
        self.store_key()
        result = self.fixer('run', 'fix-grammar', '--json')
        self.assert_ok(result)
        outcome = json.loads(result.stdout)
        self.assertEqual(sorted(outcome), ['action', 'detail', 'error', 'historyId', 'outcome', 'reason'])
        self.assertEqual(outcome['outcome'], 'pasteSent')
        self.assertEqual(outcome['action'], 'fix-grammar')
        self.assertEqual(outcome['historyId'], self.history_entries()[0]['id'])
        self.assertIsNone(outcome['reason'])
        self.assertIsNone(outcome['detail'])
        self.assertIsNone(outcome['error'])

        self.remove_fake('selection')
        nothing = self.fixer('run', 'fix-grammar', '--json')
        self.assertEqual(nothing.returncode, 1)
        self.assertEqual(json.loads(nothing.stdout)['outcome'], 'noSelection')

    def test_run_with_an_incomplete_answer_pastes_nothing_and_last_prints_the_partial_text(self):
        self.store_key()
        self.gemini.answer_with(generate_answer('partial te', 'MAX_TOKENS'))
        result = self.fixer('run', 'fix-grammar')
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr,
                         'Gemini returned an incomplete response. The partial result is in history.\n')
        self.assertIsNone(self.fake_file('pasted'))
        self.assertEqual(self.fake_file('clipboard'), PREVIOUS_CLIPBOARD)

        last = self.fixer('last')
        self.assert_ok(last)
        self.assertEqual(last.stdout, 'partial te\n')

    def test_run_with_an_error_status_fails_and_retry_puts_the_answer_on_the_clipboard(self):
        self.store_key()
        self.gemini.answer_with({'error': {'code': 500, 'message': 'Internal error', 'status': 'INTERNAL'}}, 500)
        failed = self.fixer('run', 'fix-grammar')
        self.assert_sentence_failure(failed, 'HTTP 500: Internal error')
        self.assertIsNone(self.fake_file('pasted'))
        first = self.history_entries()[0]
        self.assertEqual(first['status'], 'failed')

        self.gemini.answer_with()
        retried = self.fixer('retry')
        self.assert_ok(retried)
        self.assertEqual(retried.stdout, 'The result is on the clipboard. A retry only fills the clipboard.\n')
        self.assertEqual(self.fake_file('clipboard'), ANSWER)
        self.assertIsNone(self.fake_file('pasted'))

        requests = self.gemini.generate_requests()
        self.assertEqual(len(requests), 2)
        self.assertEqual(json.loads(requests[1]['body'])['contents'][0]['parts'][0]['text'], self.expected_prompt())
        retry_entry = next(e for e in self.history_entries() if e['id'] != first['id'])
        self.assertEqual(retry_entry['retryOf'], first['id'])
        self.assertEqual(retry_entry['delivery'], 'copied')
        self.assert_not_in_arguments(SELECTION, ANSWER)

    def test_a_second_run_during_a_slow_run_is_busy(self):
        self.store_key()
        self.gemini.answer_with(delay=SLOW_SECONDS)
        first = self.start('run', 'fix-grammar')
        self.wait_for(lambda: self.gemini.generate_requests(), 'the first request')

        second = self.fixer('run', 'fix-grammar')
        self.assertEqual(second.returncode, 1)
        self.assertEqual(second.stderr, BUSY_SENTENCE + '\n')

        self.gemini.release.set()
        code, stdout, stderr = self.finish(first)
        self.assertEqual(code, 0, stderr)
        self.assertEqual(stdout, 'Paste sent.\n')
        self.assertEqual(len(self.gemini.generate_requests()), 1)
        self.assertEqual(self.fake_file('pasted'), ANSWER)

    def test_cancel_stops_a_slow_run_and_leaves_the_clipboard_alone(self):
        self.store_key()
        self.gemini.answer_with(delay=SLOW_SECONDS)
        running = self.start('run', 'fix-grammar')
        self.wait_for(lambda: self.gemini.generate_requests(), 'the request')

        cancelled = self.fixer('cancel')
        self.assert_ok(cancelled)
        self.assertEqual(cancelled.stdout, 'Cancelled the running action.\n')

        code, _, stderr = self.finish(running)
        self.assertEqual(code, 1)
        self.assertEqual(stderr, 'Cancelled.\n')
        self.assertIsNone(self.fake_file('pasted'))
        self.assertEqual(self.fake_file('clipboard'), PREVIOUS_CLIPBOARD)
        self.assertEqual([e['status'] for e in self.history_entries()], ['cancelled'])

    def test_cancel_with_nothing_running_fails(self):
        result = self.fixer('cancel')
        self.assertEqual(result.returncode, 1)
        self.assertEqual(result.stderr, 'Nothing is running.\n')

    def test_run_outside_hyprland_fails_without_calling_any_tool(self):
        self.store_key()
        env = dict(self.env)
        del env['HYPRLAND_INSTANCE_SIGNATURE']
        result = self.fixer('run', 'fix-grammar', env=env)
        self.assert_sentence_failure(result, 'Hyprland')
        self.assertEqual(self.calls(), [])
        self.assertEqual(self.gemini.requests, [])
        # Where it cannot work, Fixer creates nothing: no first action, no folder.
        for top in (self.config_home, self.state_home, self.runtime_home):
            self.assertEqual(os.listdir(top), [], top)

    def test_run_without_wl_clipboard_shows_what_is_missing(self):
        # A Hyprland session where a program is missing. A hotkey has no
        # terminal, so the notification is how the user learns what to install.
        self.store_key()
        os.remove(os.path.join(self.tools, 'wl-copy'))
        os.remove(os.path.join(self.tools, 'wl-paste'))
        env = dict(self.env, PATH=self.tools)
        result = self.fixer('run', 'fix-grammar', env=env)
        self.assert_sentence_failure(result, 'Not installed: wl-copy, wl-paste')
        notices = self.calls('omarchy-notification-send')
        self.assertEqual(len(notices), 1)
        self.assertIn('Fixer cannot work in this Hyprland session. Not installed: wl-copy, wl-paste.',
                      notices[0]['args'])
        self.assertEqual(self.calls('hyprctl'), [])
        self.assertEqual(self.gemini.requests, [])
        self.assertEqual(os.listdir(self.config_home), [])

    def test_run_with_a_broken_config_says_so_in_a_notification_too(self):
        self.store_key()
        os.makedirs(os.path.join(self.config_home, 'fixer'))
        with open(os.path.join(self.config_home, 'fixer', 'config.json'), 'w') as handle:
            handle.write('{ this is not JSON')
        result = self.fixer('run', 'fix-grammar')
        self.assert_sentence_failure(result, 'config.json')
        notices = self.calls('omarchy-notification-send')
        self.assertEqual(len(notices), 1)
        self.assertIn('config.json', ' '.join(notices[0]['args']))
        self.assertEqual(self.calls('hyprctl'), [])
        self.assertEqual(self.gemini.requests, [])
        self.assertFalse(os.path.exists(self.actions_dir()))

        # --quiet still prints the sentence and shows nothing.
        quiet = self.fixer('run', 'fix-grammar', '--quiet')
        self.assert_sentence_failure(quiet, 'config.json')
        self.assertEqual(len(self.calls('omarchy-notification-send')), 1)

        # A retry has no terminal either.
        again = self.fixer('retry')
        self.assert_sentence_failure(again, 'config.json')
        self.assertEqual(len(self.calls('omarchy-notification-send')), 2)

        # Outside Hyprland the command was typed: the sentence is printed and nothing is shown.
        env = dict(self.env)
        del env['HYPRLAND_INSTANCE_SIGNATURE']
        outside = self.fixer('run', 'fix-grammar', env=env)
        self.assert_sentence_failure(outside, 'config.json')
        self.assertEqual(len(self.calls('omarchy-notification-send')), 2)

    def test_last_on_a_terminal_replaces_control_characters_and_a_pipe_gets_them(self):
        self.store_key()
        hostile = 'safe \x1b]0;title\x07 text'
        self.gemini.answer_with(generate_answer(hostile))
        self.assert_ok(self.fixer('run', 'fix-grammar'))

        # A pipe or a file gets the result byte for byte.
        self.assertEqual(self.fixer('last').stdout, hostile + '\n')

        # A terminal does not get the escape sequence.
        master, slave = pty.openpty()
        try:
            process = subprocess.Popen([FIXER, 'last'], stdin=subprocess.DEVNULL, stdout=slave,
                                       stderr=subprocess.PIPE, env=self.env)
            process.wait(timeout=60)
            os.close(slave)
            slave = None
            shown = b''
            while True:
                try:
                    chunk = os.read(master, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                shown += chunk
        finally:
            os.close(master)
            if slave is not None:
                os.close(slave)
        text = shown.decode()
        self.assertEqual(process.returncode, 0)
        self.assertNotIn('\x1b', text)
        self.assertNotIn('\x07', text)
        self.assertIn('safe \ufffd]0;title\ufffd text', text)

    def test_history_and_runtime_files_are_private(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        directory = self.history_dir()
        self.assertEqual(stat.S_IMODE(os.stat(directory).st_mode), 0o700)
        names = os.listdir(directory)
        self.assertEqual(len(names), 1)
        self.assertRegex(names[0], r'^[0-9]{8}T[0-9]{9}Z-[0-9a-f-]{36}\.json$')
        self.assertEqual(stat.S_IMODE(os.stat(os.path.join(directory, names[0])).st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(os.stat(os.path.join(self.runtime_home, 'fixer')).st_mode), 0o700)
        # Fixer keeps no key file of its own: the key lives in the keyring.
        for top in (self.config_home, self.state_home, self.runtime_home):
            for folder, _, files in os.walk(top):
                self.assertFalse([name for name in files if 'key' in name.lower()], folder)

    # ---- Last and history ----------------------------------------------------------

    def test_last_prints_copies_and_describes_the_last_result(self):
        self.assert_sentence_failure(self.fixer('last'), 'There is no result yet')
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))

        plain = self.fixer('last')
        self.assert_ok(plain)
        self.assertEqual(plain.stdout, ANSWER + '\n')

        as_json = self.fixer('last', '--json')
        self.assert_ok(as_json)
        last = json.loads(as_json.stdout)
        self.assertEqual(sorted(last), ['action', 'createdAt', 'delivery', 'id', 'result', 'status'])
        self.assertEqual(last['action'], 'Fix grammar')
        self.assertEqual(last['status'], 'succeeded')
        self.assertEqual(last['delivery'], 'pasteSent')
        self.assertEqual(last['result'], ANSWER)
        self.assertRegex(last['createdAt'], r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$')

        copied = self.fixer('last', '--copy')
        self.assert_ok(copied)
        self.assertEqual(copied.stdout, 'Copied the last result to the clipboard.\n')
        self.assertEqual(self.fake_file('clipboard'), ANSWER)
        self.assertNotIn('--sensitive', self.calls('wl-copy')[-1]['args'])
        self.assert_not_in_arguments(ANSWER)

    def test_last_copy_outside_hyprland_fails(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        env = dict(self.env)
        del env['HYPRLAND_INSTANCE_SIGNATURE']
        self.assert_sentence_failure(self.fixer('last', '--copy', env=env), 'Hyprland')

    def test_history_lists_entries_without_their_texts_and_clear_deletes_them(self):
        empty = self.fixer('history')
        self.assert_ok(empty)
        self.assertEqual(empty.stderr, 'There is no history yet.\n')

        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        entry = self.history_entries()[0]

        plain = self.fixer('history')
        self.assert_ok(plain)
        line = plain.stdout.rstrip('\n')
        self.assertEqual(len(plain.stdout.splitlines()), 1)
        self.assertRegex(line, r'^\d{4}-\d\d-\d\d \d\d:\d\d  succeeded  pasteSent  Fix grammar  %s$'
                         % entry['id'][:8])

        as_json = self.fixer('history', '--json', '--limit', '5')
        self.assert_ok(as_json)
        listing = json.loads(as_json.stdout)
        self.assertEqual(listing['directory'], self.history_dir())
        self.assertEqual(len(listing['entries']), 1)
        item = listing['entries'][0]
        self.assertEqual(sorted(item), sorted(['id', 'createdAt', 'updatedAt', 'action', 'status', 'stage',
                                               'delivery', 'errorMessage', 'sourceChars', 'resultChars',
                                               'retryOf']))
        self.assertEqual(item['id'], entry['id'])
        self.assertEqual(item['sourceChars'], len(SELECTION))
        self.assertEqual(item['resultChars'], len(ANSWER))
        self.assertIsNone(item['retryOf'])
        self.assertNotIn(SELECTION, as_json.stdout)
        self.assertNotIn(ANSWER, as_json.stdout)

        self.assert_sentence_failure(self.fixer('history', '--limit', '0'), '--limit')

        cleared = self.fixer('history', 'clear')
        self.assert_ok(cleared)
        self.assertEqual(cleared.stdout, 'Deleted 1 entry.\n')
        self.assertEqual(self.history_entries(), [])

    def test_history_marks_a_dead_run_interrupted(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        path = os.path.join(self.history_dir(), os.listdir(self.history_dir())[0])
        with open(path) as handle:
            entry = json.load(handle)
        entry['status'] = 'running'
        entry['pid'] = 999999
        with open(path, 'w') as handle:
            json.dump(entry, handle)

        result = self.fixer('history', '--json')
        self.assert_ok(result)
        self.assertEqual(json.loads(result.stdout)['entries'][0]['status'], 'interrupted')

    # ---- The window program --------------------------------------------------------

    def test_open_without_a_window_program_says_so(self):
        result = self.fixer('open')
        self.assert_sentence_failure(result, 'no window program')
        self.assertEqual(self.calls('hyprctl'), [])

    def test_open_becomes_the_window_program_with_its_arguments(self):
        self.install_window()
        result = self.fixer('open', '--grab', 'shot.png', '--builtin')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'the window got: --grab shot.png --builtin\n')
        self.assertEqual([c['args'] for c in self.calls('fixer-window')], [['--grab', 'shot.png', '--builtin']])
        # The exit code is the window program's own.
        self.assertEqual(self.fixer('open', '--fail').returncode, 3)

    def test_help_for_open_is_the_window_programs_own(self):
        self.install_window()
        result = self.fixer('help', 'open')
        self.assert_ok(result)
        self.assertEqual(result.stdout, 'the window got: --help\n')

    def test_a_plain_open_starts_the_window_when_none_is_open(self):
        self.install_window()
        self.set_fake('clients', json.dumps([{'address': '0x1', 'class': 'firefox', 'title': 'fixer'}]))
        self.assert_ok(self.fixer('open'))
        self.assertEqual([c['args'] for c in self.calls('fixer-window')], [[]])
        self.assertEqual([c['args'] for c in self.calls('hyprctl')], [['clients', '-j']])

    def test_a_plain_open_focuses_the_window_that_is_already_open(self):
        self.install_window()
        self.set_fake('clients', json.dumps([{'address': '0x1', 'class': 'firefox'},
                                             {'address': '0x55aa00000002', 'class': 'fixer'}]))
        result = self.fixer('open')
        self.assert_ok(result)
        self.assertEqual(result.stdout, '')
        self.assertEqual(self.calls('fixer-window'), [])
        self.assertEqual([c['args'] for c in self.calls('hyprctl')],
                         [['clients', '-j'], ['dispatch', 'hl.dsp.focus({ window = "address:0x55aa00000002" })']])

    def test_open_starts_the_window_when_the_open_one_cannot_be_focused(self):
        self.install_window()
        self.set_fake('clients', json.dumps([{'address': '0x55aa00000002', 'class': 'fixer'}]))
        self.set_fake('focus.fails', '1')
        self.assert_ok(self.fixer('open'))
        self.assertEqual([c['args'] for c in self.calls('fixer-window')], [[]])

    def test_open_with_arguments_never_looks_for_an_open_window(self):
        self.install_window()
        self.set_fake('clients', json.dumps([{'address': '0x55aa00000002', 'class': 'fixer'}]))
        self.assert_ok(self.fixer('open', '--builtin'))
        self.assertEqual([c['args'] for c in self.calls('fixer-window')], [['--builtin']])
        self.assertEqual(self.calls('hyprctl'), [])

    def test_notifications_offer_the_window_only_when_there_is_one(self):
        self.store_key()
        self.set_fake('tags', '["terminal"]')
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        without = self.calls('omarchy-notification-send')[-1]['args']
        self.assertNotIn('Open', without)

        self.install_window()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        with_window = self.calls('omarchy-notification-send')[-1]['args']
        position = with_window.index('--action')
        self.assertEqual(with_window[position:position + 4], ['--action', 'Open', 'fixer', 'open'])

        report = json.loads(self.fixer('doctor', '--json').stdout)
        self.assertEqual({c['id']: c['level'] for c in report['checks']}['window'], 'ok')

    def test_the_real_window_answers_help_and_version_without_a_display(self):
        self.use_real_window()
        del self.env['QT_QPA_PLATFORM']
        helped = self.fixer('help', 'open')
        self.assert_ok(helped)
        self.assertTrue(helped.stdout.startswith('Usage: fixer open [options]\n'))
        for option in ('--builtin', '--eject', '--demo', '--grab', '--size'):
            self.assertIn(option, helped.stdout)
        version = self.fixer('open', '--version')
        self.assert_ok(version)
        self.assertEqual(version.stdout, self.fixer('--version').stdout)

    def test_the_real_window_refuses_what_it_does_not_know(self):
        self.use_real_window()
        self.assert_sentence_failure(self.fixer('open', '--frobnicate'), 'fixer open --help')
        self.assert_sentence_failure(self.fixer('open', 'somewhere'), 'somewhere')
        self.assert_sentence_failure(self.fixer('open', '--size', 'huge'), '1200x800')
        self.assert_sentence_failure(self.fixer('open', '--show', 'everything'), 'help, key or confirm')

    def test_eject_copies_the_windows_files_and_never_replaces_one(self):
        self.use_real_window()
        folder = os.path.join(self.config_dir(), 'window')
        first = self.fixer('open', '--eject')
        self.assert_ok(first)
        names = sorted(os.listdir(folder))
        self.assertIn('Main.qml', names)
        self.assertTrue(len(names) >= 7 and all(name.endswith('.qml') for name in names), names)
        self.assertEqual(first.stdout.count('Wrote '), len(names))
        self.assertIn(folder, first.stdout)

        with open(os.path.join(folder, 'Hint.qml'), 'w') as handle:
            handle.write('// mine\n')
        again = self.fixer('open', '--eject')
        self.assert_ok(again)
        self.assertNotIn('Wrote ', again.stdout)
        self.assertIn('%d files were already there' % len(names), again.stdout)
        with open(os.path.join(folder, 'Hint.qml')) as handle:
            self.assertEqual(handle.read(), '// mine\n')

        # A fresh copy for comparing goes somewhere else and leaves the user's alone.
        elsewhere = os.path.join(self.root, 'fresh copy')
        for form in (['--to', elsewhere], ['--to=' + elsewhere + '2']):
            fresh = self.fixer('open', '--eject', *form)
            self.assert_ok(fresh)
            self.assertEqual(fresh.stdout.count('Wrote '), len(names))
            self.assertNotIn('fixer open now shows', fresh.stdout)
        self.assertEqual(sorted(os.listdir(elsewhere)), names)
        self.assertEqual(sorted(os.listdir(elsewhere + '2')), names)
        with open(os.path.join(folder, 'Hint.qml')) as handle:
            self.assertEqual(handle.read(), '// mine\n')
        self.assert_sentence_failure(self.fixer('open', '--eject', '--to'), '--to takes the folder')
        # A mistyped option must not end in files written to the user's own
        # folder: every argument is checked before anything is copied.
        before = sorted(os.listdir(folder))
        for wrong in (['-to', elsewhere + '3'], ['--target', elsewhere + '3'], ['--to-dir=' + elsewhere + '3'],
                      ['somewhere']):
            self.assert_sentence_failure(self.fixer('open', '--eject', '--force', *wrong), 'fixer open --help')
        self.assertFalse(os.path.exists(elsewhere + '3'))
        self.assertEqual(sorted(os.listdir(folder)), before)
        with open(os.path.join(folder, 'Hint.qml')) as handle:
            self.assertEqual(handle.read(), '// mine\n')

        forced = self.fixer('open', '--eject', '--force')
        self.assert_ok(forced)
        self.assertEqual(forced.stdout.count('Wrote '), len(names))
        with open(os.path.join(folder, 'Hint.qml')) as handle:
            self.assertNotEqual(handle.read(), '// mine\n')

    def test_the_demo_window_is_drawn_and_touches_nothing(self):
        self.use_real_window()
        picture = os.path.join(self.root, 'demo.png')
        result = self.fixer('open', '--demo', '--grab', picture, '--size', '900x600')
        self.assert_ok(result)
        with open(picture, 'rb') as handle:
            self.assertEqual(handle.read(8), b'\x89PNG\r\n\x1a\n')
        # A picture is drawn in memory even where the session names a desktop:
        # it never puts a window on the user's screen. Both ways of writing it.
        self.env['QT_QPA_PLATFORM'] = 'wayland'
        self.env['WAYLAND_DISPLAY'] = 'no-such-display'
        for form in (['--grab', picture + '2'], ['--grab=' + picture + '3']):
            self.assert_ok(self.fixer('open', '--demo', *form))
        self.assertGreater(os.path.getsize(picture + '2'), 2000)
        self.assertGreater(os.path.getsize(picture + '3'), 2000)
        self.assertFalse(os.path.exists(self.config_dir()))
        self.assertFalse(os.path.exists(self.history_dir()))
        # Not even Qt's cache of the compiled layout is left behind.
        self.assertFalse(os.path.exists(os.path.join(self.root, 'cache')))
        self.assertEqual(os.listdir(self.home), [])
        # The one thing it asks the desktop: how round Hyprland's windows are.
        for call in self.calls():
            self.assertEqual((call['tool'], call['args']), ('hyprctl', ['-j', 'getoption', 'decoration:rounding']))

    def test_the_window_draws_the_users_own_history(self):
        self.use_real_window()
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        picture = os.path.join(self.root, 'window.png')
        result = self.fixer('open', '--grab', picture)
        self.assert_ok(result)
        self.assertGreater(os.path.getsize(picture), 2000)
        # Looking changes nothing: the entry is as the run left it.
        entries = self.history_entries()
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]['status'], 'succeeded')
        # The key was asked for, and neither it nor any text went to a command line.
        self.assertTrue(any(c['args'][:1] == ['lookup'] for c in self.calls('secret-tool')))
        self.assert_not_in_arguments(API_KEY, SELECTION, ANSWER)

    def test_a_broken_window_of_the_users_does_not_stop_the_built_in_one(self):
        self.use_real_window()
        self.write_config_file(os.path.join('window', 'Main.qml'), 'import QtQuick\nWindow { nonsense here }\n')
        picture = os.path.join(self.root, 'fallback.png')
        result = self.fixer('open', '--grab', picture)
        self.assert_ok(result)
        self.assertGreater(os.path.getsize(picture), 2000)
        self.assertIn('Main.qml', result.stderr)

    # ---- Settings files --------------------------------------------------------------

    def test_config_shows_files_and_defaults_and_creates_nothing(self):
        result = self.fixer('config')
        self.assert_ok(result)
        self.assertEqual(result.stderr, '')
        self.assertRegex(result.stdout, r'(?m)^  settings +%s +not there$'
                         % re.escape(os.path.join(self.config_dir(), 'config.json')))
        self.assertRegex(result.stdout, r'(?m)^  window +%s +not there$'
                         % re.escape(os.path.join(self.config_dir(), 'window.json')))
        self.assertRegex(result.stdout, r'(?m)^    retention_days +30$')
        self.assertRegex(result.stdout, r'(?m)^    font_size +"auto"$')
        self.assertRegex(result.stdout, r'(?m)^    key_next +\["J", "Down"\]$')
        self.assertNotRegex(result.stdout, r'(?m)^  \* ')
        for line in result.stdout.splitlines():
            self.assertEqual(line, line.rstrip())
        self.assertFalse(os.path.exists(self.config_dir()))

    def test_config_marks_what_differs_and_reads_comments(self):
        self.write_config_file('config.json', '{\n  // a week is enough\n  "retention_days": 7,\n}\n')
        self.write_config_file('window.json', '{"font_size": 15, "key_quit": ["Q", "Ctrl+W"], /* later */ }')
        result = self.fixer('config')
        self.assert_ok(result)
        self.assertRegex(result.stdout, r'(?m)^  \* retention_days +7   \(default: 30\)$')
        self.assertRegex(result.stdout, r'(?m)^  \* font_size +15   \(default: "auto"\)$')
        self.assertRegex(result.stdout, r'(?m)^  \* key_quit +\["Q", "Ctrl\+W"\]   \(default: \["Q"\]\)$')
        self.assertRegex(result.stdout, r'(?m)^  settings +\S+ +there$')

        as_json = json.loads(self.fixer('config', '--json').stdout)
        self.assertEqual(as_json['settings']['retention_days'], 7)
        self.assertEqual(as_json['settings']['paste_settle_ms'], 500)
        self.assertEqual(as_json['window']['font_size'], 15)
        self.assertEqual(as_json['window']['key_quit'], ['Q', 'Ctrl+W'])
        self.assertEqual(as_json['window']['color_accent'], 'auto')
        self.assertTrue(as_json['files']['settings']['exists'])
        self.assertFalse(as_json['files']['texts']['exists'])
        self.assertEqual(as_json['problems'], [])
        self.assertEqual(as_json['unknownKeys'], [])

    def test_a_syntax_error_in_a_settings_file_is_reported_with_its_line_everywhere(self):
        self.store_key()
        self.write_config_file('config.json', '{\n  "retention_days": 7\n  "paste_settle_ms": 300\n}\n')
        expected = r'config\.json is not valid JSON: .+ at line 3\.'
        shown = self.fixer('config')
        self.assertEqual(shown.returncode, 1)
        self.assertRegex(shown.stderr, expected)
        doctor = json.loads(self.fixer('doctor', '--json').stdout)
        self.assertRegex([c['message'] for c in doctor['checks'] if c['id'] == 'config'][0], expected)
        # A hotkey has no terminal: the notification carries the same sentence.
        run = self.fixer('run', 'fix-grammar')
        self.assertEqual(run.returncode, 1)
        self.assertRegex(run.stderr, expected)
        self.assertRegex(' '.join(self.calls('omarchy-notification-send')[-1]['args']), expected)

    def test_a_catalog_that_cannot_be_used_is_reported_and_one_with_comments_works(self):
        self.store_key()
        self.remove_fake('selection')
        self.write_config_file(os.path.join('i18n', 'en.json'),
                               '{\n  // my own words\n  "No text selected": "Select something first",\n}\n')
        self.write_config_file(os.path.join('i18n', 'ru.json'), '{"Cancel": "Стоп"\n "Retry": "Ещё"}')
        self.assertEqual(self.fixer('run', 'fix-grammar').returncode, 1)
        self.assertIn('Select something first', self.calls('omarchy-notification-send')[-1]['args'])

        report = json.loads(self.fixer('doctor', '--json').stdout)
        texts = [c for c in report['checks'] if c['id'] == 'texts']
        self.assertEqual(len(texts), 1)
        self.assertEqual(texts[0]['level'], 'warning')
        self.assertRegex(texts[0]['message'], r'^i18n/ru\.json is not valid JSON: .+ at line 2\.$')
        # `fixer config` says it too, and does not fail for it: the settings
        # that were asked for are all there, and a catalog only changes words.
        shown = self.fixer('config')
        self.assert_ok(shown)
        self.assertRegex(shown.stderr, r'i18n/ru\.json is not valid JSON: .+ at line 2\.')
        as_json = self.fixer('config', '--json')
        self.assert_ok(as_json)
        self.assertEqual(len(json.loads(as_json.stdout)['catalogProblems']), 1)
        self.assertEqual(json.loads(as_json.stdout)['problems'], [])
        self.assertNotIn('Стоп', shown.stderr + shown.stdout + json.dumps(report, ensure_ascii=False))

    def test_settings_that_are_a_link_to_nowhere_stop_a_run_and_delete_nothing(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        # History older than the default retention, kept on purpose by settings
        # that live in a folder which is not there today.
        path = os.path.join(self.history_dir(), os.listdir(self.history_dir())[0])
        old = time.time() - 200 * 24 * 3600
        with open(path) as handle:
            entry = json.load(handle)
        entry['updatedAt'] = '2026-01-01T00:00:00.000Z'
        with open(path, 'w') as handle:
            json.dump(entry, handle)
        os.utime(path, (old, old))
        link = os.path.join(self.config_dir(), 'config.json')
        os.symlink(os.path.join(self.root, 'dotfiles', 'config.json'), link)

        expected = 'config.json is a link that leads nowhere.'
        for command in (['run', 'fix-grammar'], ['last'], ['history']):
            result = self.fixer(*command)
            self.assertEqual(result.returncode, 1, command)
            self.assertIn(expected, result.stderr)
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        report = json.loads(self.fixer('doctor', '--json').stdout)
        self.assertEqual([c['message'] for c in report['checks'] if c['id'] == 'config'], [expected])
        self.assertRegex(self.fixer('config').stdout, r'(?m)^  settings +\S+ +there$')
        # And the link is the user's: init does not write a file over it.
        init = self.fixer('config', 'init')
        self.assert_ok(init)
        self.assertIn(link + ' is already there; it was left alone.', init.stdout)
        self.assertTrue(os.path.islink(link))

    def age_the_only_entry(self):
        """Makes the one entry in history look as old as last winter."""
        names = os.listdir(self.history_dir())
        self.assertEqual(len(names), 1)
        path = os.path.join(self.history_dir(), names[0])
        with open(path) as handle:
            entry = json.load(handle)
        entry['updatedAt'] = '2026-01-01T00:00:00.000Z'
        with open(path, 'w') as handle:
            json.dump(entry, handle)

    def settle(self, path):
        """Makes a folder look as if nothing had changed in it for an hour."""
        then = time.time() - 3600
        os.utime(path, (then, then))

    def test_history_is_cleaned_up_by_the_retention_that_is_written_down(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.age_the_only_entry()
        # Kept forever, on purpose.
        self.write_config_file('config.json', '{"retention_days": 0}')
        for command in (['last'], ['history']):
            self.assert_ok(self.fixer(*command))
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        # Ninety days: the entry from last winter goes, at once.
        self.write_config_file('config.json', '{\n  // a season\n  "retention_days": 90,\n}\n')
        self.fixer('history')
        self.assertEqual(os.listdir(self.history_dir()), [])

    def test_a_misspelt_retention_deletes_nothing_and_is_said(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.age_the_only_entry()
        # Meant to keep history forever. The key Fixer reads is retention_days,
        # so the default of thirty days is in effect, and it must not be used
        # to delete what was meant to stay.
        self.write_config_file('config.json', '{"retention_day": 0}')
        self.settle(self.config_dir())
        for command in (['last'], ['history']):
            self.assert_ok(self.fixer(*command))
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        # A run cleans up when it ends. Not this one.
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.assertEqual(len(os.listdir(self.history_dir())), 2)

        warning = ('config.json: retention_day looks like retention_days misspelt. Nothing is deleted from history '
                   'until it is corrected or removed.')
        report = json.loads(self.fixer('doctor', '--json').stdout)
        config_checks = [c for c in report['checks'] if c['id'] == 'config']
        self.assertEqual([c['message'] for c in config_checks],
                         ['config.json has unknown keys: retention_day.', warning])
        self.assertEqual([c['level'] for c in config_checks], ['warning', 'warning'])
        shown = self.fixer('config')
        self.assert_ok(shown)
        self.assertIn('Unknown key in config.json: retention_day.', shown.stderr)
        self.assertIn(warning, shown.stderr)
        as_json = self.fixer('config', '--json')
        self.assert_ok(as_json)
        self.assertEqual(json.loads(as_json.stdout)['warnings'], [warning])
        self.assertEqual(json.loads(as_json.stdout)['problems'], [])

        # The window puts history right when it opens; not by guessing either.
        if os.access(WINDOW, os.X_OK):
            self.use_real_window()
            self.assert_ok(self.fixer('open', '--grab', os.path.join(self.root, 'shot.png')))
            self.assertEqual(len(os.listdir(self.history_dir())), 2)

        # Spelt right, the old entry goes and today's stays.
        self.write_config_file('config.json', '{"retention_days": 30}')
        self.assert_ok(self.fixer('history'))
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        self.assertEqual(json.loads(self.fixer('config', '--json').stdout)['warnings'], [])

    def test_without_settings_history_is_cleaned_up_once_their_folder_is_quiet(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.age_the_only_entry()
        self.assertFalse(os.path.lexists(os.path.join(self.config_dir(), 'config.json')))
        # Something changed in the folder this very moment. An editor that
        # saves config.json by moving the old file out of the way looks just
        # like this for an instant, so the file is not yet taken for missing.
        os.utime(self.config_dir(), None)
        for command in (['last'], ['history']):
            self.assert_ok(self.fixer(*command))
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        # Nothing changed there for a while: there is no config.json, the
        # default of thirty days applies, and the entry from last winter goes.
        self.settle(self.config_dir())
        self.fixer('history')
        self.assertEqual(os.listdir(self.history_dir()), [])

    def test_a_settings_file_with_nothing_in_it_stops_a_run_and_deletes_nothing(self):
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        self.age_the_only_entry()
        # What an editor that died while saving leaves behind, or a slip of
        # the hand: it says nothing about how long history is to be kept.
        for text in ('', '  \n\t\n', '// nothing yet\n', 'null\n', '{\n  "retention_days": 0'):
            self.write_config_file('config.json', text)
            self.settle(self.config_dir())
            for command in (['run', 'fix-grammar'], ['retry'], ['last'], ['history'], ['history', 'clear']):
                result = self.fixer(*command)
                self.assertEqual(result.returncode, 1, (text, command))
                self.assertRegex(result.stderr,
                                 r'config\.json (is not valid JSON: .+ at line \d+\.|must be a JSON object\.)',
                                 (text, command))
            self.assertEqual(len(os.listdir(self.history_dir())), 1, text)
        # An empty object is a file that says "the defaults".
        self.write_config_file('config.json', '{}')
        self.fixer('history')
        self.assertEqual(os.listdir(self.history_dir()), [])

    def test_a_settings_folder_that_is_a_link_to_nowhere_deletes_nothing_either(self):
        # GNU stow links the whole of ~/.config/fixer into the dotfiles. With
        # those not mounted, no settings file can be seen at all; history must
        # not be judged by the defaults then, by any command or by the window.
        self.store_key()
        self.assert_ok(self.fixer('run', 'fix-grammar'))
        path = os.path.join(self.history_dir(), os.listdir(self.history_dir())[0])
        with open(path) as handle:
            entry = json.load(handle)
        entry['updatedAt'] = '2026-01-01T00:00:00.000Z'
        with open(path, 'w') as handle:
            json.dump(entry, handle)
        os.rename(self.config_dir(), self.config_dir() + '.elsewhere')
        os.symlink(os.path.join(self.root, 'dotfiles', 'fixer'), self.config_dir())

        expected = 'config.json cannot be read: %s is a link that leads nowhere.' % self.config_dir()
        for command in (['run', 'fix-grammar'], ['retry'], ['last'], ['history'], ['history', 'clear']):
            result = self.fixer(*command)
            self.assertEqual(result.returncode, 1, command)
            self.assertIn(expected, result.stderr, command)
        self.assertEqual(len(os.listdir(self.history_dir())), 1)
        report = json.loads(self.fixer('doctor', '--json').stdout)
        self.assertEqual([c['message'] for c in report['checks'] if c['id'] == 'config'][0], expected)
        shown = self.fixer('config')
        self.assertEqual(shown.returncode, 1)
        self.assertIn(expected, shown.stderr)
        self.assert_sentence_failure(self.fixer('config', 'init'), 'could not be created')
        self.assertTrue(os.path.islink(self.config_dir()))

        # The window puts history right when it opens; not by guessing either.
        if os.access(WINDOW, os.X_OK):
            self.use_real_window()
            self.assert_ok(self.fixer('open', '--grab', os.path.join(self.root, 'shot.png')))
            self.assertEqual(len(os.listdir(self.history_dir())), 1)

    def test_config_reports_a_mistake_and_shows_what_is_in_effect(self):
        self.write_config_file('config.json', '{"retention_days": 5, "colour": true}')
        self.write_config_file('window.json', '{"font_size": "huge"}')
        result = self.fixer('config')
        self.assertEqual(result.returncode, 1)
        self.assertIn('config.json: retention_days must be 0, 7, 30 or 90.', result.stderr)
        self.assertIn('window.json: font_size must be', result.stderr)
        self.assertIn('Unknown key in config.json: colour.', result.stderr)
        # Until the mistake is corrected the defaults are what is in effect.
        self.assertRegex(result.stdout, r'(?m)^    retention_days +30$')
        as_json = self.fixer('config', '--json')
        self.assertEqual(as_json.returncode, 1)
        self.assertEqual(len(json.loads(as_json.stdout)['problems']), 2)

    def test_config_init_writes_commented_files_and_never_replaces_one(self):
        self.write_config_file('window.json', '{"font_size": 15}')
        result = self.fixer('config', 'init')
        self.assert_ok(result)
        settings = os.path.join(self.config_dir(), 'config.json')
        window = os.path.join(self.config_dir(), 'window.json')
        self.assertEqual(result.stdout, 'Wrote %s.\n%s is already there; it was left alone.\n' % (settings, window))
        with open(window) as handle:
            self.assertEqual(handle.read(), '{"font_size": 15}')
        with open(settings) as handle:
            text = handle.read()
        self.assertTrue(text.startswith('// Fixer settings: how a run behaves.\n'))
        self.assertIn('    // "retention_days": 30,\n', text)
        # The long list is one line too: uncommenting a setting is always one line.
        self.assertRegex(text, r'(?m)^    // "terminal_classes": \["Alacritty", .*"termite"\],$')
        for line in text.splitlines():
            self.assertTrue(line == '' or line in '{}' or line.lstrip().startswith('//'), line)

        # The written file is valid and changes nothing.
        shown = self.fixer('config')
        self.assert_ok(shown)
        self.assertRegex(shown.stdout, r'(?m)^    retention_days +30$')
        report = json.loads(self.fixer('doctor', '--json').stdout)
        messages = [c['message'] for c in report['checks'] if c['id'] == 'config']
        self.assertEqual(messages, ['config.json is valid.', 'window.json is valid.'])

        # Removing the two slashes changes exactly that setting.
        with open(settings, 'w') as handle:
            handle.write(text.replace('// "retention_days": 30,', '"retention_days": 90,'))
        self.assertRegex(self.fixer('config').stdout, r'(?m)^  \* retention_days +90   \(default: 30\)$')

    def test_config_init_writes_the_window_file_too(self):
        self.assert_ok(self.fixer('config', 'init'))
        with open(os.path.join(self.config_dir(), 'window.json')) as handle:
            text = handle.read()
        self.assertTrue(text.startswith('// Fixer window: '))
        self.assertIn('    // "color_accent": "auto",\n', text)
        self.assertIn('    // "key_next": ["J", "Down"],\n', text)
        self.assertIn(os.path.join(self.config_dir(), 'window'), text)
        self.assert_sentence_failure(self.fixer('config', 'bogus'), 'fixer config init')

    def test_the_users_own_catalog_rewords_a_notification(self):
        self.store_key()
        self.remove_fake('selection')
        self.write_config_file(os.path.join('i18n', 'en.json'), json.dumps({'No text selected': 'Select something first'}))
        result = self.fixer('run', 'fix-grammar')
        self.assertEqual(result.returncode, 1)
        shown = self.calls('omarchy-notification-send')[-1]['args']
        self.assertIn('Select something first', shown)
        self.assertNotIn('No text selected', shown)
        # What a script reads stays the English it was written against.
        self.assertIn('No text is selected', result.stderr + result.stdout)


if __name__ == '__main__':
    unittest.main()
