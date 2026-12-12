// Scratch stores these English values independently of the displayed labels.
export const keyMenuOptions: Array<[string, string]> = [
  ['スペース', 'space'],
  ['上向き矢印', 'up arrow'],
  ['下向き矢印', 'down arrow'],
  ['右向き矢印', 'right arrow'],
  ['左向き矢印', 'left arrow'],
  ['どれかの', 'any'],
  ...'abcdefghijklmnopqrstuvwxyz0123456789'.split('').map((key): [string, string] => [key, key]),
]
