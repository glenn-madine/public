// Converts readme.md (the Markdown subset used there) to readme.docx.
// Supports: # / ## / ### headings, paragraphs, - bullets (nested by indent),
// 1. numbered lists, pipe tables, ``` code blocks, **bold** and `code`.
const fs = require('fs');
const {
  Document, Packer, Paragraph, TextRun, HeadingLevel, Table, TableRow, TableCell,
  WidthType, ShadingType, BorderStyle, AlignmentType, LevelFormat, Footer, Header,
  PageNumber, TabStopType,
} = require('docx');

const FONT = 'Calibri';
const MONO = 'Consolas';
const ACCENT = '1F4E79';
const PAGE_W = 12240, MARGIN = 1080;           // US Letter, 0.75" margins
const CONTENT_W = PAGE_W - 2 * MARGIN;          // 10080 DXA

const md = fs.readFileSync(process.argv[2], 'utf8').replace(/\r\n/g, '\n').split('\n');

// --- inline: **bold** and `code` --------------------------------------------
function runs(text, base = {}) {
  const out = [];
  const re = /(\*\*[^*]+\*\*|`[^`]+`)/g;
  let last = 0, m;
  while ((m = re.exec(text)) !== null) {
    if (m.index > last) out.push(new TextRun({ text: text.slice(last, m.index), ...base }));
    const tok = m[0];
    if (tok.startsWith('**')) out.push(new TextRun({ text: tok.slice(2, -2), bold: true, ...base }));
    else out.push(new TextRun({ text: tok.slice(1, -1), font: MONO, size: (base.size || 21) - 2, color: '7A1F1F', ...base, font: MONO }));
    last = m.index + tok.length;
  }
  if (last < text.length) out.push(new TextRun({ text: text.slice(last), ...base }));
  return out;
}

const children = [];
let numberedInstance = 0;
let title = '';

function splitRow(line) {
  let s = line.trim();
  if (s.startsWith('|')) s = s.slice(1);
  if (s.endsWith('|')) s = s.slice(0, -1);
  // split on | not inside `code`
  const cells = [];
  let cur = '', inCode = false;
  for (const ch of s) {
    if (ch === '`') inCode = !inCode;
    if (ch === '|' && !inCode) { cells.push(cur.trim()); cur = ''; } else cur += ch;
  }
  cells.push(cur.trim());
  return cells;
}

const border = { style: BorderStyle.SINGLE, size: 4, color: 'BFBFBF' };
const borders = { top: border, bottom: border, left: border, right: border };

function makeTable(rows) {
  const header = rows[0];
  const body = rows.slice(2);
  const n = header.length;
  // Column widths proportional to content length (clamped), summing to CONTENT_W.
  const lens = header.map((h, i) => {
    const all = [h, ...body.map(r => r[i] || '')].map(c => c.replace(/[`*]/g, '').length);
    const avg = all.reduce((a, b) => a + b, 0) / all.length;
    // Never narrower than the longest single word (headers are bold: +15%).
    const words = [h, ...body.map(r => r[i] || '')].flatMap(c => c.replace(/[`*]/g, '').split(/\s+/));
    const longest = Math.max(...words.map(w => w.length)) * 1.15 + 2;
    return Math.max(Math.min(Math.max(Math.max(...all) * 0.35 + avg * 0.65, 8), 90), longest);
  });
  const total = lens.reduce((a, b) => a + b, 0);
  const widths = lens.map(l => Math.floor(CONTENT_W * l / total));
  widths[n - 1] += CONTENT_W - widths.reduce((a, b) => a + b, 0);

  const mkRow = (cells, isHeader) => new TableRow({
    tableHeader: isHeader,
    cantSplit: true,
    children: cells.map((c, i) => new TableCell({
      borders,
      width: { size: widths[i], type: WidthType.DXA },
      shading: isHeader ? { fill: ACCENT, type: ShadingType.CLEAR, color: 'auto' } : undefined,
      margins: { top: 60, bottom: 60, left: 100, right: 100 },
      children: [new Paragraph({
        spacing: { before: 0, after: 0 },
        children: runs(c, isHeader ? { bold: true, color: 'FFFFFF', size: 19 } : { size: 19 }),
      })],
    })),
  });
  return new Table({
    width: { size: CONTENT_W, type: WidthType.DXA },
    columnWidths: widths,
    rows: [mkRow(header, true), ...body.map(r => mkRow(Array.from({ length: n }, (_, i) => r[i] || ''), false))],
  });
}

let i = 0;
while (i < md.length) {
  const line = md[i];

  if (line.startsWith('```')) {                       // code block
    const code = [];
    i++;
    while (i < md.length && !md[i].startsWith('```')) code.push(md[i++]);
    i++;
    code.forEach((c, k) => children.push(new Paragraph({
      shading: { fill: 'F2F2F2', type: ShadingType.CLEAR, color: 'auto' },
      border: k === 0 ? { top: { style: BorderStyle.SINGLE, size: 4, color: 'D9D9D9', space: 4 } } :
              k === code.length - 1 ? { bottom: { style: BorderStyle.SINGLE, size: 4, color: 'D9D9D9', space: 4 } } : undefined,
      spacing: { before: 0, after: k === code.length - 1 ? 160 : 0, line: 240 },
      indent: { left: 120, right: 120 },
      keepLines: true,
      keepNext: k < code.length - 1,
      children: [new TextRun({ text: c.length ? c : ' ', font: MONO, size: 17 })],
    })));
    continue;
  }

  if (line.startsWith('|')) {                          // table
    const rows = [];
    while (i < md.length && md[i].startsWith('|')) rows.push(splitRow(md[i++]));
    children.push(makeTable(rows));
    children.push(new Paragraph({ spacing: { before: 0, after: 120 }, children: [] }));
    continue;
  }

  let m;
  if ((m = /^(#{1,3}) (.*)$/.exec(line))) {           // headings
    const level = m[1].length;
    if (level === 1) {
      title = m[2];
      children.push(new Paragraph({ heading: HeadingLevel.TITLE, children: [new TextRun(m[2])] }));
    } else {
      const lv = level === 2 ? HeadingLevel.HEADING_1 : HeadingLevel.HEADING_2;
      children.push(new Paragraph({ heading: lv, children: runs(m[2]) }));
    }
    i++;
    continue;
  }

  if ((m = /^( *)- (.*)$/.exec(line))) {               // bullets
    const level = Math.min(Math.floor(m[1].length / 2), 2) > 0 ? 1 : 0;
    children.push(new Paragraph({ numbering: { reference: 'bullets', level }, spacing: { before: 0, after: 60 }, children: runs(m[2]) }));
    i++;
    continue;
  }

  if ((m = /^\d+\. (.*)$/.exec(line))) {               // numbered list (restarts per list)
    numberedInstance++;
    while (i < md.length) {
      const n = /^\d+\. (.*)$/.exec(md[i]);
      const sub = /^ {2,}- (.*)$/.exec(md[i]);
      if (n) children.push(new Paragraph({ numbering: { reference: 'numbers', level: 0, instance: numberedInstance }, spacing: { before: 0, after: 60 }, children: runs(n[1]) }));
      else if (sub) children.push(new Paragraph({ numbering: { reference: 'bullets', level: 1 }, spacing: { before: 0, after: 60 }, children: runs(sub[1]) }));
      else break;
      i++;
    }
    continue;
  }

  if (line.trim() === '') { i++; continue; }

  // paragraph (joined lines)
  const para = [line];
  i++;
  while (i < md.length && md[i].trim() !== '' && !/^(#|\||```|- |\d+\. | +- )/.test(md[i])) para.push(md[i++]);
  children.push(new Paragraph({ spacing: { before: 0, after: 140 }, children: runs(para.join(' ')) }));
}

const doc = new Document({
  creator: 'Glenn Madine',
  title: title,
  description: 'DDLaunch+ 2.8.0 and DDLaunch+ Editor 1.0.3 documentation',
  styles: {
    default: { document: { run: { font: FONT, size: 21 } } },
    paragraphStyles: [
      { id: 'Title', name: 'Title', basedOn: 'Normal', next: 'Normal',
        run: { font: FONT, size: 48, bold: true, color: ACCENT },
        paragraph: { spacing: { before: 0, after: 120 }, keepNext: true } },
      { id: 'Heading1', name: 'Heading 1', basedOn: 'Normal', next: 'Normal', quickFormat: true,
        run: { font: FONT, size: 30, bold: true, color: ACCENT },
        paragraph: { spacing: { before: 360, after: 120 }, keepNext: true, outlineLevel: 0,
                     border: { bottom: { style: BorderStyle.SINGLE, size: 6, color: ACCENT, space: 2 } } } },
      { id: 'Heading2', name: 'Heading 2', basedOn: 'Normal', next: 'Normal', quickFormat: true,
        run: { font: FONT, size: 25, bold: true, color: '2E75B6' },
        paragraph: { spacing: { before: 240, after: 80 }, keepNext: true, outlineLevel: 1 } },
    ],
  },
  numbering: {
    config: [
      { reference: 'bullets', levels: [
        { level: 0, format: LevelFormat.BULLET, text: '•', alignment: AlignmentType.LEFT,
          style: { paragraph: { indent: { left: 540, hanging: 270 } } } },
        { level: 1, format: LevelFormat.BULLET, text: '–', alignment: AlignmentType.LEFT,
          style: { paragraph: { indent: { left: 1080, hanging: 270 } } } } ] },
      { reference: 'numbers', levels: [
        { level: 0, format: LevelFormat.DECIMAL, text: '%1.', alignment: AlignmentType.LEFT,
          style: { paragraph: { indent: { left: 540, hanging: 360 } } } } ] },
    ],
  },
  sections: [{
    properties: { page: { size: { width: PAGE_W, height: 15840 }, margin: { top: 1080, bottom: 1080, left: MARGIN, right: MARGIN } } },
    headers: { default: new Header({ children: [new Paragraph({
      alignment: AlignmentType.RIGHT,
      children: [new TextRun({ text: 'DDLaunch+ 2.8.0 / Editor 1.0.3', size: 16, color: '808080' })] })] }) },
    footers: { default: new Footer({ children: [new Paragraph({
      tabStops: [{ type: TabStopType.RIGHT, position: CONTENT_W }],
      children: [new TextRun({ text: 'DDLaunch+ Data-Driven Launcher · Glenn Madine', size: 16, color: '808080' }),
                 new TextRun({ text: '\tPage ', size: 16, color: '808080' }),
                 new TextRun({ children: [PageNumber.CURRENT], size: 16, color: '808080' }),
                 new TextRun({ text: ' of ', size: 16, color: '808080' }),
                 new TextRun({ children: [PageNumber.TOTAL_PAGES], size: 16, color: '808080' })] })] }) },
    children,
  }],
});

Packer.toBuffer(doc).then(buf => { fs.writeFileSync(process.argv[3], buf); console.log('wrote', process.argv[3]); });
