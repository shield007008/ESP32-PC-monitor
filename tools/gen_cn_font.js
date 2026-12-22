// 生成粗体中文字库（完整 GB2312 + 常用符号）和粗体 UI 西文字库，输出 LVGL C 文件到 main/fonts/
// 用法：cd tools && npm install && node gen_cn_font.js
// 中文字体源：C:\Windows\Fonts\Dengb.ttf（等线 Bold，覆盖完整 GB2312）
// 西文字体源：tools/fonts/Montserrat-Bold.ttf
'use strict';

const fs   = require('fs');
const path = require('path');
const cli  = require('lv_font_conv/lib/cli');

const FONT_PATH = 'C:\\Windows\\Fonts\\Dengb.ttf';
const UI_FONT_PATH = path.join(__dirname, 'fonts', 'Montserrat-Bold.ttf');
const OUT_DIR   = path.resolve(__dirname, '..', 'main', 'fonts');

// 完整 GB2312：符号/全角/假名/希腊/西里尔/拼音/制表区(0xA1-0xA9) + 一、二级汉字(0xB0-0xF7，6763 字)
// 另补西文字母、音乐标题常见符号
const EXTRA_SYMBOLS = 'ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖØÙÚÛÜÝÞßàáâãäåæçèéêëìíîïðñòóôõöøùúûüýþÿ•‰′″‹›‽⁄€℃№™←↑→↓■□▲△▼▽◆◇○●★☆囍';

function cnSymbols() {
  const dec = new TextDecoder('gb2312');   // WHATWG 将 gb2312 标签映射为 GBK 解码器
  const set = new Set();
  const rows = [
    [0xA1, 0xA9],   // 符号/全角 ASCII/假名/希腊/西里尔/拼音/制表符
    [0xB0, 0xF7],   // 完整 GB2312 汉字（一级 3755 + 二级 3008）
  ];
  for (const [hi0, hi1] of rows) {
    for (let hi = hi0; hi <= hi1; hi++) {
      for (let lo = 0xA1; lo <= 0xFE; lo++) {
        const ch = dec.decode(Uint8Array.of(hi, lo));
        if (ch && !ch.includes('\uFFFD')) set.add(ch);
      }
    }
  }
  for (const ch of EXTRA_SYMBOLS) set.add(ch);
  return [...set].join('');
}

const symbols = cnSymbols();
console.log(`中文字符集：${symbols.length} 个字符`);

async function convert(fontPath, charsetDesc, args, out) {
  console.time(path.basename(out));
  await cli.run(['--font', fontPath, ...args, '-o', out]);
  console.timeEnd(path.basename(out));
  // lv_font_conv 模板的条件 include（lvgl/lvgl.h）在 ESP-IDF 组件里不可达，替换为直接 include
  let src = fs.readFileSync(out, 'utf8');
  src = src.replace(
    /#ifdef LV_LVGL_H_INCLUDE_SIMPLE\n#include "lvgl\.h"\n#else\n#include "lvgl\/lvgl\.h"\n#endif/,
    '#include "lvgl.h"');
  fs.writeFileSync(out, src);
}

const cnJobs = [
  { size: 32, name: 'font_cn_32' },   // 歌名
  { size: 16, name: 'font_cn_16' },   // 艺术家 / 状态文字
];

// 西文 UI 使用粗体 Montserrat，替换原细体内置字体（纯图标标签仍用内置符号字体）
const uiSizes = [16, 20, 24, 28, 32, 36];
const uiJobs = uiSizes.map(size => ({ size, name: `font_bold_${size}` }));

(async () => {
  for (const { size, name } of cnJobs) {
    const out = path.join(OUT_DIR, `${name}.c`);
    await convert(
      FONT_PATH,
      '--symbols <完整GB2312+常用符号，由 tools/gen_cn_font.js 生成> --size ' + size +
        ' --bpp 4 --format lvgl --no-compress --no-kerning --lv-font-name ' + name,
      ['-r', '0x20-0x7F', '--symbols', symbols,
       '--size', String(size), '--bpp', '4', '--format', 'lvgl',
       '--no-compress', '--no-kerning', '--lv-font-name', name],
      out);
  }
  for (const { size, name } of uiJobs) {
    const out = path.join(OUT_DIR, `${name}.c`);
    await convert(
      UI_FONT_PATH,
      '-r 0x20-0x7F --symbols ° --size ' + size +
        ' --bpp 4 --format lvgl --no-compress --no-kerning --lv-font-name ' + name,
      ['-r', '0x20-0x7F', '--symbols', '°',
       '--size', String(size), '--bpp', '4', '--format', 'lvgl',
       '--no-compress', '--no-kerning', '--lv-font-name', name],
      out);
  }
})();
