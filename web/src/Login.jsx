// Login and password change. The gateway starts with admin/admin and keeps
// everything else locked until a new password is saved.
import { useState } from 'preact/hooks';
import { session, login, changePassword, toast } from './store.js';

export function Login() {
  const [user, setUser] = useState('');
  const [password, setPassword] = useState('');
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);

  async function submit(event) {
    event.preventDefault();
    setBusy(true);
    setError('');
    try {
      await login(user.trim(), password);
    } catch (e) {
      setError(e.message);
      setPassword('');
    } finally {
      setBusy(false);
    }
  }

  return (
    <form class="card login-form" onSubmit={submit}>
      <h3>Log in</h3>
      <input name="username" autocomplete="username" placeholder="User name" autoFocus
        value={user} onInput={(e) => setUser(e.target.value)} />
      <input name="password" type="password" autocomplete="current-password" placeholder="Password"
        value={password} onInput={(e) => setPassword(e.target.value)} />
      {error && <div class="rule-error">{error}</div>}
      <button class="primary" type="submit" disabled={busy || !user || !password}>
        {busy ? 'Checking…' : 'Log in'}
      </button>
      <div class="hint">
        First start: user <code>admin</code>, password <code>admin</code>. Forgot the password?
        Hold the BOOT button on the board for 10 seconds to restore admin/admin.
      </div>
    </form>
  );
}

export function PasswordForm({ forced = false }) {
  const [current, setCurrent] = useState('');
  const [user, setUser] = useState(session.value?.user || 'admin');
  const [password, setPassword] = useState('');
  const [confirm, setConfirm] = useState('');
  const [error, setError] = useState('');
  const [busy, setBusy] = useState(false);

  async function submit(event) {
    event.preventDefault();
    setError('');
    if (password !== confirm) return setError('The new passwords do not match');
    if (password.length < 8) return setError('The new password needs at least 8 characters');
    setBusy(true);
    try {
      await changePassword(current, user.trim(), password);
      setCurrent(''); setPassword(''); setConfirm('');
      toast(forced ? 'Password saved' : 'Password changed. Other browsers were logged out.');
    } catch (e) {
      setError(e.message);
    } finally {
      setBusy(false);
    }
  }

  return (
    <form class={`password-form ${forced ? 'card' : ''}`} onSubmit={submit}>
      {forced && <h3>Set your own password</h3>}
      {forced && (
        <div class="banner">
          The gateway still uses the default admin/admin login. Choose a new password to continue.
        </div>
      )}
      <input name="username" autocomplete="username" placeholder="User name"
        value={user} onInput={(e) => setUser(e.target.value)} />
      <input name="current" type="password" autocomplete="current-password"
        placeholder={forced ? 'Current password (admin)' : 'Current password'}
        value={current} onInput={(e) => setCurrent(e.target.value)} />
      <input name="new-password" type="password" autocomplete="new-password"
        placeholder="New password (8+ characters)"
        value={password} onInput={(e) => setPassword(e.target.value)} />
      <input name="confirm-password" type="password" autocomplete="new-password"
        placeholder="Repeat the new password"
        value={confirm} onInput={(e) => setConfirm(e.target.value)} />
      {error && <div class="rule-error">{error}</div>}
      <button class="primary" type="submit" disabled={busy || !current || !password || !user}>
        {busy ? 'Saving…' : 'Save new password'}
      </button>
    </form>
  );
}
