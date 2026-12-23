const fs = require('fs');
const PDFKit = require('pdfkit');

const markdown = fs.readFileSync('EXPLICACION.md', 'utf8');
const lines = markdown.split('\n');

// Build a list of sections: {type: 'heading'|'text', content: string, level?: number}
const sections = [];
let i = 0;
while (i < lines.length) {
  const line = lines[i];
  if (!line) {
    i++; continue;
  }
  const headerMatch = line.match(/^(#{1,6})\s(.*)$/);
  if (headerMatch) {
    const level = headerMatch[1].length;
    const text = headerMatch[2];
    sections.push({ type: 'heading', content: text, level: level });
    i++;
  } else {
    // collect paragraphs until next heading or end
    let paraLines = [];
    while (i < lines.length) {
      const l = lines[i];
      if (!l) { i++; continue; }
      const hm = l.match(/^(#{1,6})\s/);
      if (hm) break;
      paraLines.push(l);
      i++;
    }
    const content = paraLines.join(' ').replace(/&/g, '&').replace(/</g, '<').replace(/>/g, '>');
    if (content.trim()) {
      sections.push({ type: 'text', content: content });
    }
  }
}

const doc = new PDFKit({ size: 'A4', margin: 40 });
const out = fs.createWriteStream('Explicacion_Firmware.pdf');

doc.on('end', () => {
  console.log('PDF generated: Explicacion_Firmware.pdf');
});
doc.on('error', (err) => { console.error('PDF error:', err); });

// Helper to add a heading
function addHeading(level, text) {
  const fontSizes = { 1: 22, 2: 18, 3: 14, 4: 12, 5: 11, 6: 10 };
  const fsSize = fontSizes[level] || 12;
  doc.fontSize(fsSize);
  doc.text(text, { align: 'center' });
  if (level <= 3) {
    // add underline
    const lineHeight = fsSize * 0.2;
    const y = doc.currentLine ? doc.currentLine.y : doc.y;
    doc.moveTo(doc.page.width - 40, y + lineHeight);
    doc.lineTo(doc.page.width - 40 + 5, y + lineHeight);
    doc.stroke();
  }
  doc.moveDown(0.5 + level * 0.3);
}

// Helper to add a paragraph
function addParagraph(text) {
  doc.fontSize(10).text(text, { align: 'justify' });
  doc.moveDown(0.1);
}

// Start PDF
for (const sec of sections) {
  if (sec.type === 'heading') {
    addHeading(sec.level, sec.content);
  } else {
    addParagraph(sec.content);
  }
}

doc.end();
doc.pipe(out);