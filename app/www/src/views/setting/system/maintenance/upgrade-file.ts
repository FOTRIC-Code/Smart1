/** File-picker filter: firmware upgrades are .bin packages only. */
export const UPGRADE_FILE_ACCEPT = '.bin';

export function isUpgradeBinFile(name: string): boolean {
  const base = name.trim().split(/[/\\]/).pop() ?? '';
  return base.length > '.bin'.length && base.toLowerCase().endsWith('.bin');
}
