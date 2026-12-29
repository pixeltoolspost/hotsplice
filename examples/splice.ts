// SPDX-License-Identifier: GPL-3.0-only
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { once } from 'node:events';

type Progress = { event: 'progress'; phase: number; job_index: number; job_count: number };
type Result = { version: 1; status: number; result: unknown; message: string | null };

async function splice(binary: string, master: string, patch: string, position: string, output: string) {
  const child = spawn(binary, ['--json', '-i', master, '-patch', patch, '-at', position, output], {
    stdio: ['ignore', 'pipe', 'pipe'],
  });
  const closed = once(child, 'close');
  let stdout = '';
  child.stdout.setEncoding('utf8').on('data', (chunk: string) => { stdout += chunk; });
  const events = createInterface({ input: child.stderr });
  const consumed = (async () => {
    for await (const line of events) {
      if (!line.startsWith('{"event":')) {
        process.stderr.write(line + '\n');
        continue;
      }
      const progress = JSON.parse(line) as Progress;
      process.stderr.write(`phase=${progress.phase} job=${progress.job_index}\n`);
    }
  })();
  const [[exitCode]] = await Promise.all([closed, consumed]);
  if (exitCode === null) throw new Error('Hot/Splice did not exit normally');
  const result = JSON.parse(stdout) as Result;
  if (result.version !== 1 || result.status !== exitCode) throw new Error('Invalid Hot/Splice result');
  process.stdout.write(JSON.stringify(result) + '\n');
  return result.status;
}

const args = process.argv.slice(2);
if (args.length !== 5) {
  console.error('Usage: node splice.ts HOTSPLICE MASTER PATCH POSITION OUTPUT');
  process.exitCode = 2;
} else {
  try {
    process.exitCode = await splice(args[0], args[1], args[2], args[3], args[4]);
  } catch (error) {
    console.error(error);
    process.exitCode = 8;
  }
}
