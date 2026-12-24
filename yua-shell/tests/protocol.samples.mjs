import { writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import { requests, events, navigation } from './protocol.fixtures.mjs';

export { requests, events, navigation, byType } from './protocol.fixtures.mjs';

// Running this module directly exports one serialized WebView message per line for the native reader.
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href && process.argv[2]) {
  const lines = [...requests, ...events, ...navigation].map((sample) => JSON.stringify(sample));
  writeFileSync(process.argv[2], lines.join('\n') + '\n', 'utf8');
}
