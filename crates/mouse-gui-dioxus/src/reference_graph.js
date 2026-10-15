// Reference & Semantic Landscape Canvas 2D Engine
window.__mountReferenceGraph = function(rawData) {
    let data = null;
    try {
        data = typeof rawData === 'string' ? JSON.parse(rawData) : rawData;
    } catch(e) {
        console.error("Failed to parse graph data", e);
        return;
    }

    const canvas = document.getElementById('reference-graph-canvas');
    if (!canvas) return;

    const tooltip = document.getElementById('graph-tooltip');
    const ctx = canvas.getContext('2d');
    if (!ctx) return;

    const clusterColors = [
        "#3b82f6", "#10b981", "#8b5cf6", "#ec4899", 
        "#f97316", "#06b6d4", "#eab308", "#6366f1"
    ];

    let mode = data.mode || "reference";
    let nodes = data.nodes || [];
    let edges = data.edges || [];
    let selectedId = data.selected_id || null;
    let showCitations = data.show_citations !== false;
    let clusterLabels = data.cluster_labels || [];

    let nodeMap = new Map();
    nodes.forEach(n => nodeMap.set(n.id, n));

    let outboundMap = new Map();
    let inboundMap = new Map();
    edges.forEach(e => {
        if (!outboundMap.has(e.source)) outboundMap.set(e.source, new Set());
        outboundMap.get(e.source).add(e.target);

        if (!inboundMap.has(e.target)) inboundMap.set(e.target, new Set());
        inboundMap.get(e.target).add(e.source);
    });

    if (!window.__refGraphState) {
        window.__refGraphState = {
            panX: 500,
            panY: 400,
            zoom: 0.35,
            fitZoom: 0.35,
            initialized: false,
            hoveredNode: null,
            isDragging: false,
            lastMouseX: 0,
            lastMouseY: 0,
            dragDistance: 0
        };
    }
    let state = window.__refGraphState;

    function fitToBounds(paddingRatio = 0.86) {
        if (!nodes || nodes.length === 0) return;
        const parent = canvas.parentElement;
        const width = parent ? parent.clientWidth : 1000;
        const height = parent ? parent.clientHeight : 700;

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
        state.fitZoom = Math.max(0.04, optimalZoom);
        state.zoom = state.fitZoom;
        state.panX = (width / 2) - (centerX * state.zoom);
        state.panY = (height / 2) - (centerY * state.zoom);
        state.initialized = true;
        draw();
    }

    function resizeCanvas() {
        const parent = canvas.parentElement;
        if (!parent) return;
        const rect = parent.getBoundingClientRect();
        const dpr = window.devicePixelRatio || 1;
        canvas.width = rect.width * dpr;
        canvas.height = rect.height * dpr;
        canvas.style.width = rect.width + 'px';
        canvas.style.height = rect.height + 'px';
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        ctx.scale(dpr, dpr);

        if (!state.initialized) {
            fitToBounds(0.86);
        } else {
            draw();
        }
    }

    function worldToScreen(wx, wy) {
        return {
            x: (wx * state.zoom) + state.panX,
            y: (wy * state.zoom) + state.panY
        };
    }

    function getNodeRadius(n) {
        const baseRadius = 4.5 + 2.0 * Math.sqrt(Math.min(n.in_degree || 0, 30));
        const baseFit = state.fitZoom || 0.35;
        const relZoom = state.zoom / baseFit;
        const zoomScale = Math.max(0.65, Math.min(3.5, Math.pow(relZoom, 0.35)));
        return baseRadius * zoomScale;
    }

    function getNodeHitRadius(n) {
        return Math.max(getNodeRadius(n) + 5, 14);
    }

    function drawArrow(x1, y1, x2, y2, color, width, alpha, targetRadius) {
        const dx = x2 - x1;
        const dy = y2 - y1;
        const dist = Math.sqrt(dx * dx + dy * dy);
        if (dist < 10) return;

        const trim = targetRadius + 2;
        const endX = x2 - (dx / dist) * trim;
        const endY = y2 - (dy / dist) * trim;

        ctx.save();
        ctx.strokeStyle = color;
        ctx.fillStyle = color;
        ctx.globalAlpha = alpha;
        ctx.lineWidth = width;

        ctx.beginPath();
        ctx.moveTo(x1, y1);
        ctx.lineTo(endX, endY);
        ctx.stroke();

        const headLen = Math.min(12, Math.max(5, 5.5 * Math.sqrt(width)));
        const angle = Math.atan2(dy, dx);
        ctx.beginPath();
        ctx.moveTo(endX, endY);
        ctx.lineTo(endX - headLen * Math.cos(angle - Math.PI / 6), endY - headLen * Math.sin(angle - Math.PI / 6));
        ctx.lineTo(endX - headLen * Math.cos(angle + Math.PI / 6), endY - headLen * Math.sin(angle + Math.PI / 6));
        ctx.closePath();
        ctx.fill();
        ctx.restore();
    }

    function drawRoundRect(ctx, x, y, w, h, r) {
        if (ctx.roundRect) {
            ctx.beginPath();
            ctx.roundRect(x, y, w, h, r);
        } else {
            ctx.beginPath();
            ctx.moveTo(x + r, y);
            ctx.lineTo(x + w - r, y);
            ctx.quadraticCurveTo(x + w, y, x + w, y + r);
            ctx.lineTo(x + w, y + h - r);
            ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h);
            ctx.lineTo(x + r, y + h);
            ctx.quadraticCurveTo(x, y + h, x, y + h - r);
            ctx.lineTo(x, y + r);
            ctx.quadraticCurveTo(x, y, x + r, y);
            ctx.closePath();
        }
    }

    function draw() {
        const parent = canvas.parentElement;
        if (!parent) return;
        const width = parent.clientWidth;
        const height = parent.clientHeight;

        const isDark = document.documentElement.getAttribute('data-theme') === 'dark';
        ctx.clearRect(0, 0, width, height);

        const baseFit = state.fitZoom || 0.35;
        const relZoom = state.zoom / baseFit;

        // Update zoom indicator badge in UI
        const zoomBadge = document.getElementById('graph-zoom-badge');
        if (zoomBadge) {
            const pct = Math.round(relZoom * 100);
            zoomBadge.textContent = pct + '%';
        }

        // 1. Subtle cosmic grid dots
        ctx.save();
        ctx.fillStyle = isDark ? 'rgba(255, 255, 255, 0.05)' : 'rgba(0, 0, 0, 0.05)';
        const gridSize = 90 * state.zoom;
        if (gridSize > 15) {
            const startX = (state.panX % gridSize);
            const startY = (state.panY % gridSize);
            for (let x = startX; x < width; x += gridSize) {
                for (let y = startY; y < height; y += gridSize) {
                    ctx.beginPath();
                    ctx.arc(x, y, 1.2, 0, Math.PI * 2);
                    ctx.fill();
                }
            }
        }
        ctx.restore();

        // 2. Semantic Cluster Centroid Watermarks (Semantic Landscape mode)
        if (mode === "semantic" && clusterLabels.length > 0 && relZoom < 4.2) {
            const labelAlpha = Math.max(0, Math.min(0.85, (4.2 - relZoom) / 3.0));
            ctx.save();
            ctx.globalAlpha = labelAlpha;
            clusterLabels.forEach(cl => {
                const pos = worldToScreen(cl.x, cl.y);
                if (pos.x < -150 || pos.x > width + 150 || pos.y < -150 || pos.y > height + 150) return;

                ctx.font = "600 12px Inter, sans-serif";
                const text = cl.label;
                const tw = ctx.measureText(text).width;
                const bw = tw + 22;
                const bh = 26;
                const bx = pos.x - bw / 2;
                const by = pos.y - bh / 2;

                ctx.fillStyle = isDark ? "rgba(30, 41, 59, 0.82)" : "rgba(241, 245, 249, 0.88)";
                ctx.strokeStyle = cl.color || "#60a5fa";
                ctx.lineWidth = 1.5;
                drawRoundRect(ctx, bx, by, bw, bh, 6);
                ctx.fill();
                ctx.stroke();

                ctx.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                ctx.textAlign = "center";
                ctx.textBaseline = "middle";
                ctx.fillText(text, pos.x, pos.y);
            });
            ctx.restore();
        }

        const activeSelected = selectedId && nodeMap.has(selectedId) ? selectedId : null;
        const activeOutbound = activeSelected && outboundMap.has(activeSelected) ? outboundMap.get(activeSelected) : new Set();
        const activeInbound = activeSelected && inboundMap.has(activeSelected) ? inboundMap.get(activeSelected) : new Set();

        // 3. Draw Citation Edges
        if (showCitations && edges.length > 0) {
            const edgeWidth = Math.max(1.0, Math.min(3.2, 1.2 * Math.pow(relZoom, 0.2)));
            edges.forEach(e => {
                const src = nodeMap.get(e.source);
                const tgt = nodeMap.get(e.target);
                if (!src || !tgt) return;

                const p1 = worldToScreen(src.x, src.y);
                const p2 = worldToScreen(tgt.x, tgt.y);
                const tgtRadius = getNodeRadius(tgt);

                if (activeSelected) {
                    if (e.source === activeSelected) {
                        // Outbound citation: Selected paper cites this target paper (Cyan)
                        drawArrow(p1.x, p1.y, p2.x, p2.y, '#38bdf8', Math.max(2.2, edgeWidth * 1.5), 0.95, tgtRadius);
                    } else if (e.target === activeSelected) {
                        // Inbound citation: Source paper cites the selected paper (Gold)
                        drawArrow(p1.x, p1.y, p2.x, p2.y, '#f59e0b', Math.max(2.2, edgeWidth * 1.5), 0.95, tgtRadius);
                    } else {
                        // Unrelated edge: faint
                        drawArrow(p1.x, p1.y, p2.x, p2.y, isDark ? '#475569' : '#94a3b8', edgeWidth * 0.75, 0.04, tgtRadius);
                    }
                } else {
                    // No paper selected: soft citation mesh
                    const alpha = mode === "semantic" ? 0.08 : 0.16;
                    drawArrow(p1.x, p1.y, p2.x, p2.y, isDark ? '#64748b' : '#94a3b8', edgeWidth, alpha, tgtRadius);
                }
            });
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

            let alpha = 0.92;
            if (activeSelected) {
                if (isSelected || isOutbound || isInbound) {
                    alpha = 1.0;
                } else {
                    alpha = 0.18;
                }
            }

            const color = clusterColors[Math.abs(n.cluster) % clusterColors.length];

            ctx.save();
            ctx.globalAlpha = alpha;

            // Halo rings for selected, neighbors, or hover
            if (isSelected) {
                radius += 4;
                ctx.strokeStyle = '#60a5fa';
                ctx.lineWidth = 3.5;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius + 4, 0, Math.PI * 2);
                ctx.stroke();

                ctx.strokeStyle = '#ffffff';
                ctx.lineWidth = 1.5;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius + 1.5, 0, Math.PI * 2);
                ctx.stroke();
            } else if (isOutbound) {
                // Outbound cited target: Cyan halo
                ctx.strokeStyle = '#38bdf8';
                ctx.lineWidth = 2.5;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                ctx.stroke();
            } else if (isInbound) {
                // Inbound citing source: Gold halo
                ctx.strokeStyle = '#f59e0b';
                ctx.lineWidth = 2.5;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                ctx.stroke();
            } else if (isHovered) {
                ctx.strokeStyle = '#ffffff';
                ctx.lineWidth = 2.0;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius + 3, 0, Math.PI * 2);
                ctx.stroke();
            }

            // Node body
            if (n.is_external) {
                ctx.fillStyle = isDark ? 'rgba(168, 85, 247, 0.25)' : 'rgba(168, 85, 247, 0.15)';
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                ctx.fill();

                ctx.strokeStyle = '#c084fc';
                ctx.lineWidth = 2.0;
                ctx.setLineDash([3, 2]);
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                ctx.stroke();
                ctx.setLineDash([]);
            } else {
                ctx.fillStyle = color;
                ctx.beginPath();
                ctx.arc(pos.x, pos.y, radius, 0, Math.PI * 2);
                ctx.fill();

                ctx.strokeStyle = isDark ? '#111827' : '#ffffff';
                ctx.lineWidth = 1.5;
                ctx.stroke();
            }

            ctx.restore();
        });

        // 5. Draw Labels with Spatial Collision Avoidance & Deep Zoom Adaptivity
        const labelCandidates = [];
        nodes.forEach(n => {
            const pos = worldToScreen(n.x, n.y);
            if (pos.x < -140 || pos.x > width + 140 || pos.y < -140 || pos.y > height + 140) return;

            const isSelected = n.id === activeSelected;
            const isHovered = state.hoveredNode && state.hoveredNode.id === n.id;
            const isOutbound = activeOutbound.has(n.id);
            const isInbound = activeInbound.has(n.id);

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
                // When zoomed in, all papers become eligible for labels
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

        // Sort descending so prominent papers claim label space first
        labelCandidates.sort((a, b) => b.priority - a.priority);

        const placedBoxes = [];
        const padding = 3;

        labelCandidates.forEach(cand => {
            const n = cand.node;
            const pos = cand.pos;
            const isSel = cand.isSelected;

            let mainText = n.author + (n.year ? ` (${n.year})` : '');
            let subText = null;

            if (isSel || cand.isHovered) {
                if (n.title) {
                    subText = n.title.length > 55 ? n.title.substring(0, 52) + '...' : n.title;
                }
            } else if (relZoom > 2.0 && n.title) {
                const maxLen = relZoom > 6.0 ? 52 : 36;
                subText = n.title.length > maxLen ? n.title.substring(0, maxLen - 3) + '...' : n.title;
            }

            ctx.font = isSel ? "bold 12px Inter, sans-serif" : "11px Inter, sans-serif";
            const mainW = ctx.measureText(mainText).width;
            let subW = 0;
            if (subText) {
                ctx.font = "10px Inter, sans-serif";
                subW = ctx.measureText(subText).width;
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

            // Spatial collision avoidance: discard if overlapping already placed label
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

            // Draw pill background
            ctx.save();
            drawRoundRect(ctx, boxX, boxY, boxW, boxH, 4);

            if (isSel) {
                ctx.fillStyle = isDark ? "rgba(30, 58, 138, 0.94)" : "rgba(239, 246, 255, 0.96)";
                ctx.strokeStyle = "#3b82f6";
                ctx.lineWidth = 1.5;
            } else if (cand.isInbound) {
                ctx.fillStyle = isDark ? "rgba(120, 53, 15, 0.90)" : "rgba(254, 243, 199, 0.96)";
                ctx.strokeStyle = "#f59e0b";
                ctx.lineWidth = 1.2;
            } else if (cand.isOutbound) {
                ctx.fillStyle = isDark ? "rgba(12, 74, 110, 0.90)" : "rgba(224, 242, 254, 0.96)";
                ctx.strokeStyle = "#0284c7";
                ctx.lineWidth = 1.2;
            } else {
                ctx.fillStyle = isDark ? "rgba(17, 24, 39, 0.88)" : "rgba(255, 255, 255, 0.94)";
                ctx.strokeStyle = isDark ? "rgba(75, 85, 99, 0.45)" : "rgba(203, 213, 225, 0.85)";
                ctx.lineWidth = 1.0;
            }
            ctx.fill();
            ctx.stroke();

            // Draw text
            ctx.textAlign = "center";
            ctx.textBaseline = "middle";

            if (subText) {
                ctx.font = isSel ? "bold 11.5px Inter, sans-serif" : "11px Inter, sans-serif";
                ctx.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                ctx.fillText(mainText, pos.x, boxY + 9);

                ctx.font = "10px Inter, sans-serif";
                ctx.fillStyle = isDark ? "#94a3b8" : "#475569";
                ctx.fillText(subText, pos.x, boxY + 23);
            } else {
                ctx.font = isSel ? "bold 11.5px Inter, sans-serif" : "11px Inter, sans-serif";
                ctx.fillStyle = isDark ? "#f8fafc" : "#0f172a";
                ctx.fillText(mainText, pos.x, boxY + (boxH / 2));
            }

            ctx.restore();
        });
    }

    if (!canvas.__refGraphAttached) {
        canvas.__refGraphAttached = true;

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
                            <div class="graph-tooltip-meta">${found.author}${found.year ? ' (' + found.year + ')' : ''} &bull; ${found.venue || 'Article'}</div>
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

                    for (let i = nodes.length - 1; i >= 0; i--) {
                        const n = nodes[i];
                        const p = worldToScreen(n.x, n.y);
                        const r = getNodeHitRadius(n);
                        const distSq = (p.x - mx) * (p.x - mx) + (p.y - my) * (p.y - my);
                        if (distSq <= r * r) {
                            selectedId = n.id;
                            if (window.__sendGraphMsg) {
                                window.__sendGraphMsg("SELECT:" + n.id);
                            }
                            draw();
                            break;
                        }
                    }
                }
            }
        });

        canvas.addEventListener('dblclick', (e) => {
            const rect = canvas.getBoundingClientRect();
            const mx = e.clientX - rect.left;
            const my = e.clientY - rect.top;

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

        window.addEventListener('resize', resizeCanvas);
    }

    window.__refGraph = {
        fitToBounds: function() {
            fitToBounds(0.86);
        },
        resetView: function() {
            fitToBounds(0.86);
        },
        zoomIn: function() {
            const parent = canvas.parentElement;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const maxZoom = 50.0;
            const newZoom = Math.min(maxZoom, state.zoom * 1.38);
            state.panX = cx - (cx - state.panX) * (newZoom / state.zoom);
            state.panY = cy - (cy - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        },
        zoomOut: function() {
            const parent = canvas.parentElement;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const minZoom = Math.max(0.03, (state.fitZoom || 0.35) * 0.2);
            const newZoom = Math.max(minZoom, state.zoom * 0.72);
            state.panX = cx - (cx - state.panX) * (newZoom / state.zoom);
            state.panY = cy - (cy - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        },
        focusSelected: function() {
            if (!selectedId || !nodeMap.has(selectedId)) return;
            const n = nodeMap.get(selectedId);
            const parent = canvas.parentElement;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            const targetZoom = Math.max(state.zoom, (state.fitZoom || 0.35) * 4.5);
            state.zoom = Math.min(50.0, targetZoom);
            state.panX = cx - (n.x * state.zoom);
            state.panY = cy - (n.y * state.zoom);
            draw();
        }
    };

    resizeCanvas();
};
