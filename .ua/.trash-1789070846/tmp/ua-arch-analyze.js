#!/usr/bin/env node
"use strict";
const fs = require("fs");

function main() {
  const inPath = process.argv[2];
  const outPath = process.argv[3];
  if (!inPath || !outPath) {
    console.error("usage: ua-arch-analyze.js <input.json> <output.json>");
    process.exit(1);
  }
  const data = JSON.parse(fs.readFileSync(inPath, "utf8"));
  const fileNodes = data.fileNodes || [];
  const importEdges = data.importEdges || [];
  const allEdges = data.allEdges || [];

  const byId = new Map(fileNodes.map((n) => [n.id, n]));
  const paths = fileNodes.map((n) => n.filePath);

  // Common prefix by path segments
  function commonPrefix(list) {
    if (!list.length) return "";
    const split = list.map((p) => p.split("/"));
    let pref = [];
    for (let i = 0; i < split[0].length; i++) {
      const seg = split[0][i];
      if (split.every((s) => s.length > i + 1 && s[i] === seg)) pref.push(seg);
      else break;
    }
    return pref.length ? pref.join("/") + "/" : "";
  }
  const prefix = commonPrefix(paths);

  function groupOf(fp) {
    let rest = fp.startsWith(prefix) ? fp.slice(prefix.length) : fp;
    const parts = rest.split("/");
    if (parts.length === 1) {
      // flat: group by extension-ish
      const name = parts[0];
      if (/\.(md|rst|txt)$/i.test(name)) return "(docs)";
      if (/\.(lua|toml|ini|json|ya?ml)$/i.test(name) || name === ".gitmodules")
        return "(build/config)";
      return "(root)";
    }
    return parts[0];
  }

  const directoryGroups = {};
  for (const n of fileNodes) {
    const g = groupOf(n.filePath);
    (directoryGroups[g] = directoryGroups[g] || []).push(n.id);
  }

  const nodeTypeGroups = {};
  for (const n of fileNodes) {
    (nodeTypeGroups[n.type] = nodeTypeGroups[n.type] || []).push(n.id);
  }

  // adjacency (imports only, among file nodes)
  const fanOut = {}, fanIn = {};
  for (const n of fileNodes) { fanOut[n.id] = 0; fanIn[n.id] = 0; }
  for (const e of importEdges) {
    if (byId.has(e.source) && byId.has(e.target)) {
      fanOut[e.source]++; fanIn[e.target]++;
    }
  }

  // cross-category edges
  const ccMap = {};
  for (const e of allEdges) {
    const s = byId.get(e.source), t = byId.get(e.target);
    if (!s || !t) continue;
    if (s.type === t.type && e.type === "imports") continue;
    const key = s.type + "->" + t.type + ":" + e.type;
    ccMap[key] = (ccMap[key] || 0) + 1;
  }
  const crossCategoryEdges = Object.entries(ccMap).map(([k, count]) => {
    const [lhs, edgeType] = k.split(":");
    const [fromType, toType] = lhs.split("->");
    return { fromType, toType, edgeType, count };
  });

  // inter-group imports
  const igMap = {};
  for (const e of importEdges) {
    const s = byId.get(e.source), t = byId.get(e.target);
    if (!s || !t) continue;
    const gs = groupOf(s.filePath), gt = groupOf(t.filePath);
    if (gs === gt) continue;
    const key = gs + "=>" + gt;
    igMap[key] = (igMap[key] || 0) + 1;
  }
  const interGroupImports = Object.entries(igMap).map(([k, count]) => {
    const [from, to] = k.split("=>");
    return { from, to, count };
  });

  // intra-group density
  const intraGroupDensity = {};
  for (const g of Object.keys(directoryGroups)) {
    let internal = 0, total = 0;
    for (const e of importEdges) {
      const s = byId.get(e.source), t = byId.get(e.target);
      if (!s || !t) continue;
      const gs = groupOf(s.filePath), gt = groupOf(t.filePath);
      if (gs === g || gt === g) total++;
      if (gs === g && gt === g) internal++;
    }
    intraGroupDensity[g] = {
      internalEdges: internal,
      totalEdges: total,
      density: total ? +(internal / total).toFixed(2) : 0,
    };
  }

  // pattern matching
  const PAT = [
    [/^(routes|api|controllers|endpoints|handlers)$/, "api"],
    [/^(services|core|lib|domain|logic)$/, "service"],
    [/^(models|db|data|persistence|repository|entities|migrations)$/, "data"],
    [/^(components|views|pages|ui|layouts|screens)$/, "ui"],
    [/^(middleware|plugins|interceptors|guards)$/, "middleware"],
    [/^(utils|helpers|common|shared|tools)$/, "utility"],
    [/^(config|constants|env|settings)$/, "config"],
    [/^(__tests__|tests?|specs?)$/, "test"],
    [/^(types|interfaces|schemas|contracts|dtos)$/, "types"],
  ];
  const patternMatches = {};
  for (const g of Object.keys(directoryGroups)) {
    let label = null;
    for (const [re, l] of PAT) if (re.test(g)) { label = l; break; }
    if (!label) {
      if (g === "(docs)") label = "documentation";
      else if (g === "(build/config)") label = "config";
      else if (g === "(root)" || g === "src") label = "mixed";
      else label = "unknown";
    }
    patternMatches[g] = label;
  }

  // file-level pattern hints
  const fileHints = {};
  for (const n of fileNodes) {
    const fp = n.filePath, base = fp.split("/").pop();
    let h = null;
    if (/\.(md|rst)$/i.test(base)) h = "documentation";
    else if (/^(README|CHANGELOG|CONTRIBUTING|LICENSE|EXCEPTIONS)/i.test(base)) h = "documentation";
    else if (/\.lua$/i.test(base) || base === "xmake.lua") h = "build";
    else if (base === ".gitmodules") h = "build";
    else if (/\.ini$/i.test(base)) h = "config";
    else if (/(^|\/)(main|SKSEPlugin)/i.test(base) || base === "main.cpp") h = "entry";
    else if (base === "pch.h") h = "build";
    else if (base === "plugin.h") h = "entry";
    else if (/\.d\.ts$/.test(base)) h = "types";
    if (h) fileHints[n.id] = h;
  }

  // deployment topology
  const infraFiles = fileNodes
    .filter((n) => /Dockerfile|docker-compose|\.tf$|\.github\/workflows|Jenkinsfile|xmake\.lua|\.gitmodules|Makefile|CMakeLists/i.test(n.filePath))
    .map((n) => n.filePath);
  const deploymentTopology = {
    hasDockerfile: false,
    hasCompose: false,
    hasK8s: false,
    hasTerraform: false,
    hasCI: false,
    hasBuildScript: fileNodes.some((n) => /xmake\.lua|CMakeLists|Makefile|build\.gradle/i.test(n.filePath)),
    infraFiles,
  };

  // data pipeline
  const dataPipeline = {
    schemaFiles: [],
    migrationFiles: [],
    dataModelFiles: fileNodes.filter((n) => (n.tags || []).includes("data-model")).map((n) => n.filePath),
    apiHandlerFiles: fileNodes.filter((n) => (n.tags || []).some((t) => /hook|event-handler/.test(t))).map((n) => n.filePath),
  };

  // doc coverage
  const groups = Object.keys(directoryGroups);
  const docGroups = groups.filter((g) => directoryGroups[g].some((id) => /\.(md|rst)$/i.test(byId.get(id).filePath)));
  const docCoverage = {
    groupsWithDocs: docGroups.length,
    totalGroups: groups.length,
    coverageRatio: groups.length ? +(docGroups.length / groups.length).toFixed(2) : 0,
    undocumentedGroups: groups.filter((g) => !docGroups.includes(g)),
  };

  // dependency direction
  const pairSeen = new Set();
  const dependencyDirection = [];
  for (const { from, to, count } of interGroupImports) {
    const key = [from, to].sort().join("|");
    if (pairSeen.has(key)) continue;
    pairSeen.add(key);
    const rev = interGroupImports.find((x) => x.from === to && x.to === from);
    const revCount = rev ? rev.count : 0;
    if (count >= revCount) dependencyDirection.push({ dependent: from, dependsOn: to });
    else dependencyDirection.push({ dependent: to, dependsOn: from });
  }

  const filesPerGroup = {};
  for (const g of groups) filesPerGroup[g] = directoryGroups[g].length;
  const nodeTypeCounts = {};
  for (const t of Object.keys(nodeTypeGroups)) nodeTypeCounts[t] = nodeTypeGroups[t].length;

  const result = {
    scriptCompleted: true,
    commonPrefix: prefix,
    directoryGroups,
    nodeTypeGroups,
    crossCategoryEdges,
    interGroupImports,
    intraGroupDensity,
    patternMatches,
    fileHints,
    deploymentTopology,
    dataPipeline,
    docCoverage,
    dependencyDirection,
    fileStats: {
      totalFileNodes: fileNodes.length,
      filesPerGroup,
      nodeTypeCounts,
    },
    fileFanIn: fanIn,
    fileFanOut: fanOut,
  };
  fs.writeFileSync(outPath, JSON.stringify(result, null, 2));
  console.log("wrote " + outPath);
}

try { main(); } catch (e) { console.error(e && e.stack || String(e)); process.exit(1); }
