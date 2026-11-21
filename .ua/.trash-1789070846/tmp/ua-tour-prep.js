const fs = require('fs');
const path = require('path');
const root = 'd:/Code/projects/ZFloorPatcher/.ua/intermediate';
const graph = JSON.parse(fs.readFileSync(path.join(root, 'assembled-graph.json'), 'utf8'));
const layers = JSON.parse(fs.readFileSync(path.join(root, 'layers.json'), 'utf8'));
const out = { nodes: graph.nodes, edges: graph.edges, layers: layers };
fs.writeFileSync('d:/Code/projects/ZFloorPatcher/.ua/tmp/ua-tour-input.json', JSON.stringify(out, null, 2));
console.log('nodes', out.nodes.length, 'edges', out.edges.length, 'layers', out.layers.length);
