import { render } from 'preact';
import { App } from './App.jsx';
import { reportError } from './store.js';
import './style.css';

// ship browser errors to the ESP32 serial log (helps field debugging)
addEventListener('error', (e) => {
  reportError(`js: ${e.message} @ ${(e.filename || '').split('/').pop()}:${e.lineno}`);
});
addEventListener('unhandledrejection', (e) => {
  reportError(`promise: ${e.reason?.message || e.reason}`);
});

render(<App />, document.getElementById('app'));
