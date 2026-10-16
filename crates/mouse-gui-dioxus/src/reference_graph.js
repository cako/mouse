// Reference & Semantic Landscape Canvas 2D Engine
// Uses a persistent context to prevent stale closures and ensure reactive data updates

(function() {
    if (!window.__refGraphContext) {
        window.__refGraphContext = {
            data: {
                mode: "reference",
                nodes: [],
                edges: [],
                nodeMap: new Map(),
                outboundMap: new Map(),
                inboundMap: new Map(),
                clusterLabels: [],
                clusterBoxes: [],
                showCitations: true,
                selectedId: null,
                selectedCluster: null
            },
            state: {
                panX: 500,
                panY: 400,
                zoom: 0.35,
                fitZoom: 0.35,
                initialized: false,
                hoveredNode: null,
                hoveredCluster: null,
                isDragging: false,
                lastMouseX: 0,
                lastMouseY: 0,
                dragDistance: 0
            },
            draw: function() {}
        };
    }

    const clusterColors = [
        "#3b82f6", "#10b981", "#8b5cf6", "#ec4899", 
        "#f97316", "#06b6d4", "#eab308", "#6366f1"
    ];

    window.__mountReferenceGraph = function(rawData) {
        let parsed = null;
        try {
            parsed = typeof rawData === 'string' ? JSON.parse(rawData) : rawData;
        } catch(e) {
            console.error("Failed to parse graph data", e);
            return;
        }

        const ctx = window.__refGraphContext;
        const nodes = parsed.nodes || [];
        const edges = parsed.edges || [];
        const selectedId = parsed.selected_id || null;
        const showCitations = parsed.show_citations !== false;
        const clusterLabels = parsed.cluster_labels || [];
        const mode = parsed.mode || "reference";
        const selectedCluster = parsed.selected_cluster !== undefined ? parsed.selected_cluster : null;

        // Reset initialization if landscape mode changed
        const prevMode = ctx.data ? ctx.data.mode : null;
        if (prevMode !== mode) {
            ctx.state.initialized = false;
        }

        const nodeMap = new Map();
        nodes.forEach(n => nodeMap.set(n.id, n));

        const outboundMap = new Map();
        const inboundMap = new Map();
        edges.forEach(e => {
            if (!outboundMap.has(e.source)) outboundMap.set(e.source, new Set());
            outboundMap.get(e.source).add(e.target);

            if (!inboundMap.has(e.target)) inboundMap.set(e.target, new Set());
            inboundMap.get(e.target).add(e.source);
        });

        // Always store latest data in context immediately
        ctx.data = {
            mode: mode,
            nodes: nodes,
            edges: edges,
            nodeMap: nodeMap,
            outboundMap: outboundMap,
            inboundMap: inboundMap,
            clusterLabels: clusterLabels,
            clusterBoxes: ctx.data.clusterBoxes || [],
            showCitations: showCitations,
            selectedId: selectedId,
            selectedCluster: selectedCluster
        };

        const tryAttachAndFit = () => {
            const canvas = document.getElementById('reference-graph-canvas');
            if (!canvas) return false;
            initCanvas(canvas);
            resizeCanvas(canvas);
            return true;
        };

        if (!tryAttachAndFit()) {
            // If Dioxus has not inserted the canvas element into the DOM yet, poll rapidly
            if (window.requestAnimationFrame) {
                requestAnimationFrame(tryAttachAndFit);
            }
            setTimeout(tryAttachAndFit, 20);
            setTimeout(tryAttachAndFit, 60);
            setTimeout(tryAttachAndFit, 150);
        } else {
            // Canvas found; schedule delayed fits in case parent flexbox layout is still reflowing
            setTimeout(tryAttachAndFit, 30);
            setTimeout(tryAttachAndFit, 100);
            setTimeout(tryAttachAndFit, 300);
        }
    };

    function fitToBounds(paddingRatio) {
        paddingRatio = paddingRatio || 0.86;
        const ctx = window.__refGraphContext;
        const canvas = document.getElementById('reference-graph-canvas');
        if (!canvas || !canvas.parentElement) return;

        const nodes = ctx.data.nodes;
        if (!nodes || nodes.length === 0) return;

        const parent = canvas.parentElement;
        const width = parent.clientWidth;
        const height = parent.clientHeight;
        if (width <= 0 || height <= 0) return; // Do not initialize with 0 dimensions

        let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
        for (let i = 0; i < nodes.length; i++) {
            const n = nodes[i];
            if (n.x < minX) minX = n.x;
            if (n.x > maxX) maxX = n.x;
            if (n.y < minY) minY = n.y;
            if (n.y > maxY) maxY = n.y;
        }

        const spanX = Math.max(30, maxX - minX);
        const spanY = Math.max(30, maxY - minY);
        const centerX = (minX + maxX) / 2;
        const centerY = (minY + maxY) / 2;

        const optimalZoom = Math.min((width * paddingRatio) / spanX, (height * paddingRatio) / spanY);
        ctx.state.fitZoom = Math.max(0.04, optimalZoom);
        ctx.state.zoom = ctx.state.fitZoom;
        ctx.state.panX = (width / 2) - (centerX * ctx.state.zoom);
        ctx.state.panY = (height / 2) - (centerY * ctx.state.zoom);
        ctx.state.initialized = true;
        draw();
    }

    function worldToScreen(wx, wy) {
        const state = window.__refGraphContext.state;
        return {
            x: (wx * state.zoom) + state.panX,
            y: (wy * state.zoom) + state.panY
        };
    }

    function getNodeRadius(n) {
        const state = window.__refGraphContext.state;
        const baseFit = state.fitZoom || 0.35;
        const relZoom = state.zoom / baseFit;
        const degreeBonus = Math.sqrt(Math.min(n.in_degree || 0, 40));
        const baseRadius = (n.is_external ? 5.2 : 6.2) + 1.6 * degreeBonus;
        const zoomScale = Math.max(0.75, Math.min(3.2, Math.pow(relZoom, 0.32)));
        return Math.max(4.2, baseRadius * zoomScale);
    }

    function getNodeHitRadius(n) {
        return Math.max(getNodeRadius(n) + 5, 14);
    }

    function drawArrow(ctx2d, x1, y1, x2, y2, color, width, alpha, targetRadius) {
        const dx = x2 - x1;
        const dy = y2 - y1;
        const dist = Math.sqrt(dx * dx + dy * dy);
        if (dist < 10) return;

        const trim = targetRadius + 2;
        const endX = x2 - (dx / dist) * trim;
        const endY = y2 - (dy / dist) * trim;

        ctx2d.save();
        ctx2d.strokeStyle = color;
        ctx2d.fillStyle = color;
        ctx2d.globalAlpha = alpha;
        ctx2d.lineWidth = width;

        ctx2d.beginPath();
        ctx2d.moveTo(x1, y1);
        ctx2d.lineTo(endX, endY);
        ctx2d.stroke();

        const headLen = Math.min(12, Math.max(5, 5.5 * Math.sqrt(width)));
        const angle = Math.atan2(dy, dx);
        ctx2d.beginPath();
        ctx2d.moveTo(endX, endY);
        ctx2d.lineTo(endX - headLen * Math.cos(angle - Math.PI / 6), endY - headLen * Math.sin(angle - Math.PI / 6));
        ctx2d.lineTo(endX - headLen * Math.cos(angle + Math.PI / 6), endY - headLen * Math.sin(angle + Math.PI / 6));
        ctx2d.closePath();
        ctx2d.fill();
        ctx2d.restore();
    }

    function drawRoundRect(ctx2d, x, y, w, h, r) {
        try {
            if (typeof ctx2d.roundRect === 'function') {
                ctx2d.beginPath();
                ctx2d.roundRect(x, y, w, h, r);
                return;
            }
        } catch(e) {}
        ctx2d.beginPath();
        ctx2d.moveTo(x + r, y);
        ctx2d.lineTo(x + w - r, y);
        ctx2d.quadraticCurveTo(x + w, y, x + w, y + r);
        ctx2d.lineTo(x + w, y + h - r);
        ctx2d.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
        ctx2d.lineTo(x + r, y + h);
        ctx2d.quadraticCurveTo(x, y + h, x, y + h - r);
        ctx2d.lineTo(x, y + r);
        ctx2d.quadraticCurveTo(x, y, x + r, y);
        ctx2d.closePath();
    }

    function draw() {
        try {
            const canvas = document.getElementById('reference-graph-canvas');
            if (!canvas) return;
            const parent = canvas.parentElement;
            if (!parent) return;

            const width = parent.clientWidth;
            const height = parent.clientHeight;
            if (width <= 0 || height <= 0) return;

            const ctx2d = canvas.getContext('2d');
            if (!ctx2d) return;

            const ctx = window.__refGraphContext;
            const g = ctx;
            const state = ctx.state;
            const data = ctx.data;
            const nodes = data.nodes || [];
            const edges = data.edges || [];
            const nodeMap = data.nodeMap;
            const outboundMap = data.outboundMap;
            const inboundMap = data.inboundMap;
            const activeSelected = data.selectedId && nodeMap.has(data.selectedId) ? data.selectedId : null;

            const selCluster = data.selectedCluster !== null && data.selectedCluster !== undefined ? Number(data.selectedCluster) : null;

            const appShell = document.querySelector('.app-shell') || document.documentElement;
            const isDark = appShell.getAttribute('data-theme') === 'dark';

            const dpr = window.devicePixelRatio || 1;
            ctx2d.setTransform(dpr, 0, 0, dpr, 0, 0);
            ctx2d.clearRect(0, 0, width, height);

            const baseFit = state.fitZoom || 0.35;
            const relZoom = state.zoom / baseFit;

            // Update zoom indicator badge in UI
            const zoomBadge = document.getElementById('graph-zoom-badge');
            if (zoomBadge) {
                const pct = Math.round(relZoom * 100);
                zoomBadge.textContent = pct + '%';
            }

            // 1. Subtle cosmic grid dots
            ctx2d.save();
            ctx2d.fillStyle = isDark ? 'rgba(255, 255, 255, 0.05)' : 'rgba(0, 0, 0, 0.05)';
            const gridSize = 90 * state.zoom;
            if (gridSize > 15) {
                const startX = (state.panX % gridSize);
                const startY = (state.panY % gridSize);
                for (let x = startX; x < width; x += gridSize) {
                    for (let y = startY; y < height; y += gridSize) {
                        ctx2d.beginPath();
                        ctx2d.arc(x, y, 1.2, 0, Math.PI * 2);
                        ctx2d.fill();
                    }
                }
            }
            ctx2d.restore();

            // 2. Interactive Topic Cluster Centroid Badges & Watermarks
            ctx.data.clusterBoxes = [];
            if (data.clusterLabels && data.clusterLabels.length > 0 && relZoom < 5.0) {
                const labelAlpha = Math.max(0.20, Math.min(0.95, (5.0 - relZoom) / 3.2));
                ctx2d.save();
                data.clusterLabels.forEach(cl => {
                    const pos = worldToScreen(cl.x, cl.y);
                    if (pos.x < -180 || pos.x > width + 180 || pos.y < -180 || pos.y > height + 180) return;

                    const clNum = Number(cl.cluster);
                    const isClusterSel = selCluster !== null && clNum === selCluster;
                    const isClusterHov = state.hoveredCluster !== null && clNum === Number(state.hoveredCluster);

                    ctx2d.font = isClusterSel ? "bold 12.5px Inter, sans-serif" : "600 12px Inter, sans-serif";
                    const countStr = cl.count ? ` (${cl.count})` : '';
                    const text = `${cl.label}${countStr}`;
                    const tw = ctx2d.measureText(text).width;
                    const bw = tw + 24;
                    const bh = 28;
                    const bx = pos.x - bw / 2;
                    const by = pos.y - bh / 2;

                    // Save screen bounding box for mouse hit-testing
                    ctx.data.clusterBoxes.push({
                        cluster: clNum,
                        label: cl.label,
                        x: bx,
                        y: by,
                        width: bw,
                        height: bh,
                        worldX: cl.x,
                        worldY: cl.y
                    });

                    ctx2d.globalAlpha = isClusterSel ? 1.0 : (isClusterHov ? 0.95 : labelAlpha);

                    if (isClusterSel) {
                        ctx2d.fillStyle = isDark ? "rgba(30, 58, 138, 0.96)" : "rgba(219, 234, 254, 0.98)";
                        ctx2d.strokeStyle = cl.color || "#3b82f6";
                        ctx2d.lineWidth = 2.5;
                    } else if (isClusterHov) {
                        ctx2d.fillStyle = isDark ? "rgba(51, 65, 85, 0.95)" : "rgba(241, 245, 249, 0.98)";
                        ctx2d.strokeStyle = "#ffffff";
                        ctx2d.lineWidth = 2.0;
                    } else {
                        ctx2d.fillStyle = isDark ? "rgba(30, 41, 59, 0.85)" : "rgba(241, 245, 249, 0.90)";
                        ctx2d.strokeStyle = cl.color || "#60a5fa";
                        ctx2d.lineWidth = 1.5;
                    }

                    drawRoundRect(ctx2d, bx, by, bw, bh, 6);
                    ctx2d.fill();
                    ctx2d.stroke();

                    ctx2d.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                    ctx2d.textAlign = "center";
                    ctx2d.textBaseline = "middle";
                    ctx2d.fillText(text, pos.x, pos.y);
                });
                ctx2d.restore();
            }

            const activeOutbound = activeSelected && outboundMap.has(activeSelected) ? outboundMap.get(activeSelected) : new Set();
            const activeInbound = activeSelected && inboundMap.has(activeSelected) ? inboundMap.get(activeSelected) : new Set();

            // 3. Draw Citation Edges
            if (data.showCitations && edges.length > 0) {
                const edgeWidth = Math.max(1.0, Math.min(3.2, 1.2 * Math.pow(relZoom, 0.2)));
                if (activeSelected) {
                    edges.forEach(e => {
                        if (e.source !== activeSelected && e.target !== activeSelected) return;
                        const src = nodeMap.get(e.source);
                        const tgt = nodeMap.get(e.target);
                        if (!src || !tgt) return;

                        const p1 = worldToScreen(src.x, src.y);
                        const p2 = worldToScreen(tgt.x, tgt.y);
                        const tgtRadius = getNodeRadius(tgt);

                        if (e.source === activeSelected) {
                            drawArrow(ctx2d, p1.x, p1.y, p2.x, p2.y, '#38bdf8', Math.max(2.2, edgeWidth * 1.5), 0.95, tgtRadius);
                        } else if (e.target === activeSelected) {
                            drawArrow(ctx2d, p1.x, p1.y, p2.x, p2.y, '#f59e0b', Math.max(2.2, edgeWidth * 1.5), 0.95, tgtRadius);
                        }
                    });
                } else {
                    const alpha = data.mode === "semantic" ? 0.08 : 0.16;
                    ctx2d.save();
                    ctx2d.strokeStyle = isDark ? '#64748b' : '#94a3b8';
                    ctx2d.lineWidth = edgeWidth;
                    ctx2d.globalAlpha = alpha;
                    ctx2d.beginPath();
                    const pad = 100;
                    edges.forEach(e => {
                        if (selCluster !== null) {
                            const s = nodeMap.get(e.source);
                            const t = nodeMap.get(e.target);
                            if (s && t && Number(s.cluster) !== selCluster && Number(t.cluster) !== selCluster) {
                                return;
                            }
                        }

                        const src = nodeMap.get(e.source);
                        const tgt = nodeMap.get(e.target);
                        if (!src || !tgt) return;

                        const p1 = worldToScreen(src.x, src.y);
                        const p2 = worldToScreen(tgt.x, tgt.y);

                        const p1Vis = p1.x >= -pad && p1.x <= width + pad && p1.y >= -pad && p1.y <= height + pad;
                        const p2Vis = p2.x >= -pad && p2.x <= width + pad && p2.y >= -pad && p2.y <= height + pad;
                        if (!p1Vis && !p2Vis) return;

                        ctx2d.moveTo(p1.x, p1.y);
                        ctx2d.lineTo(p2.x, p2.y);
                    });
                    ctx2d.stroke();
                    ctx2d.restore();
                }
            }

            // 4. Draw Nodes
            nodes.forEach(n => {
                const pos = worldToScreen(n.x, n.y);
                if (pos.x < -60 || pos.x > width + 60 || pos.y < -60 || pos.y > height + 60) return;

                let radius = getNodeRadius(n);
                const isSelected = n.id === activeSelected;
                const isHovered = state.hoveredNode && state.hoveredNode.id === n.id;
                const isOutbound = activeOutbound.has(n.id);
                const isInbound = activeInbound.has(n.id);

                const inSelectedCluster = selCluster === null || Number(n.cluster) === selCluster;

                let alpha = 0.95;
                if (activeSelected) {
                    if (isSelected || isOutbound || isInbound) {
                        alpha = 1.0;
                    } else {
                        alpha = inSelectedCluster ? 0.60 : 0.38;
                    }
                } else if (selCluster !== null) {
                    if (inSelectedCluster) {
                        alpha = 1.0;
                    } else {
                        alpha = 0.28;
                    }
                }

                const color = clusterColors[Math.abs(n.cluster || 0) % clusterColors.length];

                ctx2d.save();
                ctx2d.globalAlpha = alpha;

                // Halo rings for selected, neighbors, or hover
                if (isSelected) {
                    radius += 4;
                    ctx2d.strokeStyle = '#60a5fa';
                    ctx2d.lineWidth = 3.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius + 4, 0, Math.PI * 2);
                    ctx2d.stroke();

                    ctx2d.strokeStyle = '#ffffff';
                    ctx2d.lineWidth = 1.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius + 1.5, 0, Math.PI * 2);
                    ctx2d.stroke();
                } else if (isOutbound) {
                    ctx2d.strokeStyle = '#38bdf8';
                    ctx2d.lineWidth = 2.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                    ctx2d.stroke();
                } else if (isInbound) {
                    ctx2d.strokeStyle = '#f59e0b';
                    ctx2d.lineWidth = 2.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                    ctx2d.stroke();
                } else if (isHovered) {
                    radius += 2.0;
                    ctx2d.strokeStyle = '#ffffff';
                    ctx2d.lineWidth = 2.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                    ctx2d.stroke();
                }

                // Node body
                if (n.is_external) {
                    ctx2d.fillStyle = isDark ? '#c084fc' : '#9333ea';
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                    ctx2d.fill();

                    ctx2d.strokeStyle = isDark ? '#1e1b4b' : '#ffffff';
                    ctx2d.lineWidth = 1.5;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                    ctx2d.stroke();
                } else {
                    ctx2d.fillStyle = color;
                    ctx2d.beginPath();
                    ctx2d.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                    ctx2d.fill();

                    ctx2d.strokeStyle = isDark ? '#0f172a' : '#ffffff';
                    ctx2d.lineWidth = 1.5;
                    ctx2d.stroke();
                }

                ctx2d.restore();
            });

            // 5. Draw Labels with Spatial Collision Avoidance & Deep Zoom Adaptivity
            const labelCandidates = [];
            nodes.forEach(n => {
                const pos = worldToScreen(n.x, n.y);
                if (pos.x < -100 || pos.x > width + 100 || pos.y < -40 || pos.y > height + 40) return;

                const isSelected = n.id === activeSelected;
                const isHovered = state.hoveredNode && state.hoveredNode.id === n.id;
                const isOutbound = activeOutbound.has(n.id);
                const isInbound = activeInbound.has(n.id);

                if (selCluster !== null && Number(n.cluster) !== selCluster && !isSelected && !isInbound && !isOutbound) {
                    return;
                }

                let priority = 0;
                if (isSelected) {
                    priority = 10000;
                } else if (isHovered) {
                    priority = 5000;
                } else if (isOutbound || isInbound) {
                    priority = 2000 + (n.in_degree || 0);
                } else if (n.in_degree >= 3) {
                    priority = 600 + n.in_degree;
                } else if (relZoom > 1.4 && n.in_degree >= 1) {
                    priority = 250 + n.in_degree;
                } else if (relZoom > 2.5) {
                    priority = 100 + (n.in_degree || 0);
                } else if (relZoom > 6.0) {
                    priority = 50 + (n.in_degree || 0);
                }

                if (priority > 0) {
                    const radius = getNodeRadius(n) + (isSelected ? 4 : 0);
                    labelCandidates.push({
                        node: n,
                        pos: pos,
                        radius: radius,
                        priority: priority,
                        isSelected: isSelected,
                        isHovered: isHovered,
                        isOutbound: isOutbound,
                        isInbound: isInbound
                    });
                }
            });

            labelCandidates.sort((a, b) => b.priority - a.priority);

            const placedBoxes = [];
            const padding = 3;

            labelCandidates.forEach(cand => {
                const n = cand.node;
                const pos = cand.pos;
                const isSel = cand.isSelected;

                let mainText = (n.author || 'Unknown') + (n.year ? ` (${n.year})` : '');
                let subText = null;

                if (isSel || cand.isHovered) {
                    if (n.title) {
                        subText = n.title.length > 55 ? n.title.substring(0, 52) + '...' : n.title;
                    }
                } else if (relZoom > 2.0 && n.title) {
                    const maxLen = relZoom > 6.0 ? 52 : 36;
                    subText = n.title.length > maxLen ? n.title.substring(0, maxLen - 3) + '...' : n.title;
                }

                ctx2d.font = isSel ? "bold 12px Inter, sans-serif" : "11px Inter, sans-serif";
                const mainW = ctx2d.measureText(mainText).width;
                let subW = 0;
                if (subText) {
                    ctx2d.font = "10px Inter, sans-serif";
                    subW = ctx2d.measureText(subText).width;
                }

                const boxW = Math.max(mainW, subW) + 14;
                const boxH = subText ? 32 : 17;
                const boxX = pos.x - boxW / 2;
                const boxY = pos.y + cand.radius + 4;

                const box = {
                    x: boxX - padding,
                    y: boxY - padding,
                    w: boxW + (padding * 2),
                    h: boxH + (padding * 2)
                };

                if (!isSel) {
                    let collides = false;
                    for (let i = 0; i < placedBoxes.length; i++) {
                        const b = placedBoxes[i];
                        if (box.x < b.x + b.w && box.x + box.w > b.x &&
                            box.y < b.y + b.h && box.y + box.h > b.y) {
                            collides = true;
                            break;
                        }
                    }
                    if (collides) return;
                }

                placedBoxes.push(box);

                ctx2d.save();
                drawRoundRect(ctx2d, boxX, boxY, boxW, boxH, 4);

                if (isSel) {
                    ctx2d.fillStyle = isDark ? "rgba(30, 58, 138, 0.94)" : "rgba(239, 246, 255, 0.96)";
                    ctx2d.strokeStyle = "#3b82f6";
                    ctx2d.lineWidth = 1.5;
                } else if (n.is_external) {
                    ctx2d.fillStyle = isDark ? "rgba(88, 28, 135, 0.90)" : "rgba(243, 232, 255, 0.96)";
                    ctx2d.strokeStyle = "#c084fc";
                    ctx2d.lineWidth = 1.2;
                } else if (cand.isInbound) {
                    ctx2d.fillStyle = isDark ? "rgba(120, 53, 15, 0.90)" : "rgba(254, 243, 199, 0.96)";
                    ctx2d.strokeStyle = "#f59e0b";
                    ctx2d.lineWidth = 1.2;
                } else if (cand.isOutbound) {
                    ctx2d.fillStyle = isDark ? "rgba(12, 74, 110, 0.90)" : "rgba(224, 242, 254, 0.96)";
                    ctx2d.strokeStyle = "#0284c7";
                    ctx2d.lineWidth = 1.2;
                } else {
                    ctx2d.fillStyle = isDark ? "rgba(17, 24, 39, 0.88)" : "rgba(255, 255, 255, 0.94)";
                    ctx2d.strokeStyle = isDark ? "rgba(75, 85, 99, 0.45)" : "rgba(203, 213, 225, 0.85)";
                    ctx2d.lineWidth = 1.0;
                }
                ctx2d.fill();
                ctx2d.stroke();

                ctx2d.textAlign = "center";
                ctx2d.textBaseline = "middle";

                if (subText) {
                    ctx2d.font = isSel ? "bold 11.5px Inter, sans-serif" : "11px Inter, sans-serif";
                    ctx2d.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                    ctx2d.fillText(mainText, pos.x, boxY + 9);

                    ctx2d.font = "10px Inter, sans-serif";
                    ctx2d.fillStyle = isDark ? "#94a3b8" : "#475569";
                    ctx2d.fillText(subText, pos.x, boxY + 23);
                } else {
                    ctx2d.font = isSel ? "bold 11.5px Inter, sans-serif" : "11px Inter, sans-serif";
                    ctx2d.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                    ctx2d.fillText(mainText, pos.x, boxY + (boxH / 2));
                }

                ctx2d.restore();
            });
        } catch(err) {
            console.error("Reference graph draw error:", err);
            if (window.__sendGraphMsg) {
                window.__sendGraphMsg("ERROR:Draw failed: " + err.message);
            }
        }
    }

    window.__refGraphContext.draw = draw;

    function resizeCanvas(canvas) {
        if (!canvas) return;
        const parent = canvas.parentElement;
        if (!parent) return;
        const ctx2d = canvas.getContext('2d');
        if (!ctx2d) return;

        const w = parent.clientWidth;
        const h = parent.clientHeight;
        if (w <= 0 || h <= 0) return;

        const dpr = window.devicePixelRatio || 1;
        const targetW = Math.round(w * dpr);
        const targetH = Math.round(h * dpr);

        if (canvas.width !== targetW || canvas.height !== targetH) {
            canvas.width = targetW;
            canvas.height = targetH;
            ctx2d.setTransform(1, 0, 0, 1, 0, 0);
            ctx2d.scale(dpr, dpr);
        }

        const ctx = window.__refGraphContext;
        if (!ctx.state.initialized || ctx.state.zoom <= 0.05) {
            fitToBounds(0.86);
        } else {
            draw();
        }
    }

    function initCanvas(canvas) {
        if (!canvas || canvas.__refGraphAttached) return;
        canvas.__refGraphAttached = true;

        const ctx = window.__refGraphContext;
        const state = ctx.state;
        const tooltip = document.getElementById('graph-tooltip');

        // Observe container size changes (WebKit layout settlements & window resizing)
        if (window.ResizeObserver && canvas.parentElement) {
            try {
                const ro = new ResizeObserver(() => {
                    resizeCanvas(canvas);
                });
                ro.observe(canvas.parentElement);
                canvas.__refGraphRO = ro;
            } catch(e) {}
        }

        canvas.addEventListener('mousedown', (e) => {
            state.isDragging = true;
            state.lastMouseX = e.clientX;
            state.lastMouseY = e.clientY;
            state.dragDistance = 0;
        });

        window.addEventListener('mousemove', (e) => {
            if (state.isDragging) {
                const dx = e.clientX - state.lastMouseX;
                const dy = e.clientY - state.lastMouseY;
                state.panX += dx;
                state.panY += dy;
                state.lastMouseX = e.clientX;
                state.lastMouseY = e.clientY;
                state.dragDistance += Math.abs(dx) + Math.abs(dy);
                draw();
            } else {
                const rect = canvas.getBoundingClientRect();
                const mx = e.clientX - rect.left;
                const my = e.clientY - rect.top;

                // 1. Check hover over cluster watermark badge first
                let hoveredCluster = null;
                const cboxes = ctx.data.clusterBoxes || [];
                for (let i = cboxes.length - 1; i >= 0; i--) {
                    const cb = cboxes[i];
                    if (mx >= cb.x && mx <= cb.x + cb.width && my >= cb.y && my <= cb.y + cb.height) {
                        hoveredCluster = cb.cluster;
                        break;
                    }
                }

                if (hoveredCluster !== state.hoveredCluster) {
                    state.hoveredCluster = hoveredCluster;
                    draw();
                }

                if (hoveredCluster !== null) {
                    canvas.style.cursor = 'pointer';
                    if (tooltip) tooltip.classList.add('hidden');
                    return;
                }

                // 2. Check hover over individual paper nodes
                const nodes = ctx.data.nodes || [];
                let found = null;
                for (let i = nodes.length - 1; i >= 0; i--) {
                    const n = nodes[i];
                    const p = worldToScreen(n.x, n.y);
                    const r = getNodeHitRadius(n);
                    const distSq = (p.x - mx) * (p.x - mx) + (p.y - my) * (p.y - my);
                    if (distSq <= r * r) {
                        found = n;
                        break;
                    }
                }

                if (found !== state.hoveredNode) {
                    state.hoveredNode = found;
                    canvas.style.cursor = found ? 'pointer' : 'grab';
                    if (found && tooltip) {
                        let badgeHtml = '';
                        let extraInfo = '';
                        if (found.is_external) {
                            badgeHtml = '<div style="display:inline-block; font-size:10px; font-weight:600; padding:2px 6px; border-radius:4px; background:rgba(192,132,252,0.25); color:#c084fc; margin-bottom:6px;">🔭 Literature Discovery</div>';
                            if (found.global_citations) {
                                extraInfo += `<div style="font-size:11px; color:#c084fc; margin-bottom:4px;">🌍 ${found.global_citations.toLocaleString()} global citations</div>`;
                            }
                            if (found.doi) {
                                extraInfo += `<div style="font-size:10.5px; color:#94a3b8; font-family:monospace; margin-bottom:4px;">DOI: ${found.doi}</div>`;
                            }
                        }
                        tooltip.innerHTML = `
                            ${badgeHtml}
                            <div class="graph-tooltip-title">${found.title}</div>
                            <div class="graph-tooltip-meta">${found.author || 'Unknown'}${found.year ? ' (' + found.year + ')' : ''} &bull; ${found.venue || 'Article'}</div>
                            ${extraInfo}
                            <div class="graph-tooltip-citations">
                                <span style="color:#f59e0b;">&#x2199; ${found.in_degree} library citations</span>
                                ${found.is_external ? '' : `<span style="color:#38bdf8;">&#x2197; ${found.out_degree} references</span>`}
                            </div>
                        `;
                        tooltip.style.left = e.clientX + 'px';
                        tooltip.style.top = e.clientY + 'px';
                        tooltip.classList.remove('hidden');
                    } else if (tooltip) {
                        tooltip.classList.add('hidden');
                    }
                    draw();
                } else if (found && tooltip) {
                    tooltip.style.left = e.clientX + 'px';
                    tooltip.style.top = e.clientY + 'px';
                }
            }
        });

        window.addEventListener('mouseup', (e) => {
            if (state.isDragging) {
                state.isDragging = false;
                if (state.dragDistance < 6) {
                    const rect = canvas.getBoundingClientRect();
                    const mx = e.clientX - rect.left;
                    const my = e.clientY - rect.top;

                    // 1. Check if a cluster watermark badge was clicked
                    const cboxes = ctx.data.clusterBoxes || [];
                    let clickedCluster = null;
                    for (let i = cboxes.length - 1; i >= 0; i--) {
                        const cb = cboxes[i];
                        if (mx >= cb.x && mx <= cb.x + cb.width && my >= cb.y && my <= cb.y + cb.height) {
                            clickedCluster = cb.cluster;
                            break;
                        }
                    }

                    if (clickedCluster !== null) {
                        if (window.__refGraph) {
                            window.__refGraph.focusCluster(clickedCluster);
                        }
                        return;
                    }

                    // 2. Check if a node was clicked
                    const nodes = ctx.data.nodes || [];
                    let clickedNode = false;
                    for (let i = nodes.length - 1; i >= 0; i--) {
                        const n = nodes[i];
                        const p = worldToScreen(n.x, n.y);
                        const r = getNodeHitRadius(n);
                        const distSq = (p.x - mx) * (p.x - mx) + (p.y - my) * (p.y - my);
                        if (distSq <= r * r) {
                            ctx.data.selectedId = n.id;
                            if (window.__sendGraphMsg) {
                                window.__sendGraphMsg("SELECT:" + n.id);
                            }
                            draw();
                            clickedNode = true;
                            break;
                        }
                    }

                    // 3. Clicked empty background: deselect active node
                    if (!clickedNode && ctx.data.selectedId) {
                        ctx.data.selectedId = null;
                        if (window.__sendGraphMsg) {
                            window.__sendGraphMsg("DESELECT");
                        }
                        draw();
                    }
                }
            }
        });

        canvas.addEventListener('dblclick', (e) => {
            const rect = canvas.getBoundingClientRect();
            const mx = e.clientX - rect.left;
            const my = e.clientY - rect.top;

            const nodes = ctx.data.nodes || [];
            for (let i = nodes.length - 1; i >= 0; i--) {
                const n = nodes[i];
                const p = worldToScreen(n.x, n.y);
                const r = getNodeHitRadius(n);
                const distSq = (p.x - mx) * (p.x - mx) + (p.y - my) * (p.y - my);
                if (distSq <= r * r) {
                    if (window.__sendGraphMsg) {
                        window.__sendGraphMsg("OPEN:" + n.id);
                    }
                    break;
                }
            }
        });

        canvas.addEventListener('wheel', (e) => {
            e.preventDefault();
            const rect = canvas.getBoundingClientRect();
            const mx = e.clientX - rect.left;
            const my = e.clientY - rect.top;

            const zoomFactor = e.deltaY < 0 ? 1.15 : 0.87;
            const minZoom = Math.max(0.03, (state.fitZoom || 0.35) * 0.2);
            const maxZoom = 50.0;
            const newZoom = Math.max(minZoom, Math.min(maxZoom, state.zoom * zoomFactor));

            state.panX = mx - (mx - state.panX) * (newZoom / state.zoom);
            state.panY = my - (my - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        }, { passive: false });

        window.addEventListener('resize', () => resizeCanvas(canvas));
        resizeCanvas(canvas);
    }

    window.__refGraph = {
        fitToBounds: function() {
            fitToBounds(0.86);
        },
        resetView: function() {
            fitToBounds(0.86);
        },
        zoomIn: function() {
            const canvas = document.getElementById('reference-graph-canvas');
            const parent = canvas ? canvas.parentElement : null;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const maxZoom = 50.0;
            const state = window.__refGraphContext.state;
            const newZoom = Math.min(maxZoom, state.zoom * 1.38);
            state.panX = cx - (cx - state.panX) * (newZoom / state.zoom);
            state.panY = cy - (cy - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        },
        zoomOut: function() {
            const canvas = document.getElementById('reference-graph-canvas');
            const parent = canvas ? canvas.parentElement : null;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const state = window.__refGraphContext.state;
            const minZoom = Math.max(0.03, (state.fitZoom || 0.35) * 0.2);
            const newZoom = Math.max(minZoom, state.zoom * 0.72);
            state.panX = cx - (cx - state.panX) * (newZoom / state.zoom);
            state.panY = cy - (cy - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        },
        focusSelected: function() {
            const ctx = window.__refGraphContext;
            const data = ctx.data;
            const state = ctx.state;
            if (!data.selectedId || !data.nodeMap.has(data.selectedId)) return;
            const n = data.nodeMap.get(data.selectedId);
            const canvas = document.getElementById('reference-graph-canvas');
            const parent = canvas ? canvas.parentElement : null;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const targetZoom = Math.max(state.zoom, (state.fitZoom || 0.35) * 4.5);
            state.zoom = Math.min(50.0, targetZoom);
            state.panX = cx - (n.x * state.zoom);
            state.panY = cy - (n.y * state.zoom);
            draw();
        },
        focusCluster: function(clusterId) {
            const ctx = window.__refGraphContext;
            const data = ctx.data;
            const state = ctx.state;
            const canvas = document.getElementById('reference-graph-canvas');
            const parent = canvas ? canvas.parentElement : null;
            const width = parent ? (parent.clientWidth || 1000) : 1000;
            const height = parent ? (parent.clientHeight || 700) : 700;

            const cId = clusterId !== null && clusterId !== undefined ? Number(clusterId) : null;
            if (cId === null) {
                data.selectedCluster = null;
                fitToBounds(0.86);
                if (window.__sendGraphMsg) {
                    window.__sendGraphMsg("CLEAR_CLUSTER");
                }
                return;
            }

            if (data.selectedCluster !== null && Number(data.selectedCluster) === cId) {
                data.selectedCluster = null;
                fitToBounds(0.86);
                if (window.__sendGraphMsg) {
                    window.__sendGraphMsg("CLEAR_CLUSTER");
                }
                return;
            }

            data.selectedCluster = cId;
            if (window.__sendGraphMsg) {
                window.__sendGraphMsg("SELECT_CLUSTER:" + cId);
            }

            const clusterNodes = (data.nodes || []).filter(n => Number(n.cluster) === cId);
            if (clusterNodes.length === 0) {
                draw();
                return;
            }

            let minX = Infinity, maxX = -Infinity, minY = Infinity, maxY = -Infinity;
            clusterNodes.forEach(n => {
                if (n.x < minX) minX = n.x;
                if (n.x > maxX) maxX = n.x;
                if (n.y < minY) minY = n.y;
                if (n.y > maxY) maxY = n.y;
            });

            const spanX = Math.max(120, maxX - minX);
            const spanY = Math.max(120, maxY - minY);
            const centerX = (minX + maxX) / 2;
            const centerY = (minY + maxY) / 2;

            const optimalZoom = Math.min((width * 0.72) / spanX, (height * 0.72) / spanY);
            const targetZoom = Math.max((state.fitZoom || 0.35) * 1.2, Math.min(25.0, optimalZoom));

            state.zoom = targetZoom;
            state.panX = (width / 2) - (centerX * state.zoom);
            state.panY = (height / 2) - (centerY * state.zoom);
            draw();
        },
        clearClusterFocus: function() {
            const ctx = window.__refGraphContext;
            ctx.data.selectedCluster = null;
            fitToBounds(0.86);
            if (window.__sendGraphMsg) {
                window.__sendGraphMsg("CLEAR_CLUSTER");
            }
        }
    };
})();
