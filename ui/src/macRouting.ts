import type { AudioEndpoint, RouteItem } from './types';

export function macDestination(
  outputs: AudioEndpoint[],
  selection: string | undefined,
  original?: string,
) {
  if (selection) return outputs.find((output) => output.id === selection);
  if (original) {
    const alternate = outputs.find((output) => output.isVirtual && output.id !== original)
      ?? outputs.find((output) => output.id !== original);
    if (alternate) return alternate;
  }
  return outputs.find((output) => output.isDefault) ?? outputs[0];
}

export function inputPairs(input: AudioEndpoint | undefined, route: RouteItem) {
  const count = input?.channels ?? 0;
  const pairs = Array.from({ length: Math.ceil(count / 2) }, (_, index) => {
    const left = index * 2;
    const right = Math.min(left + 1, count - 1);
    return { left, right };
  });
  if (!pairs.some(({ left, right }) => left === route.srcChL && right === route.srcChR)) {
    pairs.push({ left: route.srcChL, right: route.srcChR });
  }
  return pairs;
}
