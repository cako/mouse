// Reference Explorer Canvas 2D Engine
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

    let nodes = data.nodes || [];
    let edges = data.edges || [];
    let selectedId = data.selected_id || null;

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
            panX: canvas.parentElement ? canvas.parentElement.clientWidth / 2 : 500,
            panY: canvas.parentElement ? canvas.parentElement.clientHeight / 2 : 400,
            zoom: 0.42,
            hoveredNode: null,
            isDragging: false,
            lastMouseX: 0,
            lastMouseY: 0,
            dragDistance: 0
        };
    }
    let state = window.__refGraphState;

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
        draw();
    }

    function worldToScreen(wx, wy) {
        return {
            x: (wx * state.zoom) + state.panX,
            y: (wy * state.zoom) + state.panY
        };
    }

    function drawArrow(x1, y1, x2, y2, color, width, alpha, targetRadius) {
        const dx = x2 - x1;
        const dy = y2 - y1;
        const dist = Math.sqrt(dx * dx + dy * dy);
        if (dist < 8) return;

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

        const headLen = Math.min(9, Math.max(5, 5 * Math.sqrt(width)));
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

        // Grid dots
        ctx.save();
        ctx.fillStyle = isDark ? 'rgba(255, 255, 255, 0.04)' : 'rgba(0, 0, 0, 0.04)';
        const gridSize = 80 * state.zoom;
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

        const activeSelected = selectedId && nodeMap.has(selectedId) ? selectedId : null;
        const activeOutbound = activeSelected && outboundMap.has(activeSelected) ? outboundMap.get(activeSelected) : new Set();
        const activeInbound = activeSelected && inboundMap.has(activeSelected) ? inboundMap.get(activeSelected) : new Set();

        // 1. Draw Edges
        edges.forEach(e => {
            const src = nodeMap.get(e.source);
            const tgt = nodeMap.get(e.target);
            if (!src || !tgt) return;

            const p1 = worldToScreen(src.x, src.y);
            const p2 = worldToScreen(tgt.x, tgt.y);
            const tgtRadius = (5.0 + 2.5 * Math.sqrt(tgt.in_degree)) * Math.max(0.6, Math.min(1.4, state.zoom));

            if (activeSelected) {
                if (e.source === activeSelected) {
                    // Outbound citation: Selected paper cites this target paper (Cyan)
                    drawArrow(p1.x, p1.y, p2.x, p2.y, '#38bdf8', 2.2, 0.95, tgtRadius);
                } else if (e.target === activeSelected) {
                    // Inbound citation: Source paper cites the selected paper (Gold)
                    drawArrow(p1.x, p1.y, p2.x, p2.y, '#f59e0b', 2.2, 0.95, tgtRadius);
                } else {
                    // Unrelated edge: faint
                    drawArrow(p1.x, p1.y, p2.x, p2.y, isDark ? '#475569' : '#94a3b8', 0.8, 0.05, tgtRadius);
                }
            } else {
                // No paper selected: draw all citation links softly
                drawArrow(p1.x, p1.y, p2.x, p2.y, isDark ? '#64748b' : '#94a3b8', 1.0, 0.16, tgtRadius);
            }
        });

        // 2. Draw Nodes
        nodes.forEach(n => {
            const pos = worldToScreen(n.x, n.y);
            if (pos.x < -50 || pos.x > width + 50 || pos.y < -50 || pos.y > height + 50) return;

            const baseRadius = 5.0 + 2.5 * Math.sqrt(n.in_degree);
            let radius = baseRadius * Math.max(0.6, Math.min(1.4, state.zoom));
            const isSelected = n.id === activeSelected;
            const isHovered = state.hoveredNode && state.hoveredNode.id === n.id;
            const isOutbound = activeOutbound.has(n.id);
            const isInbound = activeInbound.has(n.id);

            let alpha = 0.9;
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

            // Halo rings for selected or neighbors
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
                ctx.fillStyle = isDark ? 'rgba(168, 85, 247, 0.22)' : 'rgba(168, 85, 247, 0.12)';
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

        // 3. Draw Labels (Pass 2 with Spatial Collision Avoidance & Pill Badges)
        const labelCandidates = [];
        nodes.forEach(n => {
            const pos = worldToScreen(n.x, n.y);
            if (pos.x < -120 || pos.x > width + 120 || pos.y < -120 || pos.y > height + 120) return;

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
                priority = 2000 + n.in_degree;
            } else if (n.in_degree >= 4) {
                priority = 500 + n.in_degree;
            } else if (state.zoom > 0.75 && n.in_degree >= 1) {
                priority = 100 + n.in_degree;
            } else if (state.zoom > 1.2) {
                priority = 50 + n.in_degree;
            }

            if (priority > 0) {
                const baseRadius = 5.0 + 2.5 * Math.sqrt(n.in_degree);
                const radius = (baseRadius * Math.max(0.6, Math.min(1.4, state.zoom))) + (isSelected ? 4 : 0);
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

        // Sort descending so the most prominent papers claim label space first
        labelCandidates.sort((a, b) => b.priority - a.priority);

        const placedBoxes = [];
        const padding = 3;

        labelCandidates.forEach(cand => {
            const n = cand.node;
            const pos = cand.pos;
            const isSel = cand.isSelected;

            let mainText = n.author + (n.year ? ` (${n.year})` : '');
            let subText = null;

            if (isSel) {
                if (n.title) {
                    subText = n.title.length > 50 ? n.title.substring(0, 47) + '...' : n.title;
                }
            } else if (state.zoom > 1.35 && n.title) {
                subText = n.title.length > 36 ? n.title.substring(0, 33) + '...' : n.title;
            }

            ctx.font = isSel ? "bold 12px Inter, sans-serif" : "11px Inter, sans-serif";
            const mainW = ctx.measureText(mainText).width;
            let subW = 0;
            if (subText) {
                ctx.font = "10px Inter, sans-serif";
                subW = ctx.measureText(subText).width;
            }

            const boxW = Math.max(mainW, subW) + 12;
            const boxH = subText ? 31 : 16;
            const boxX = pos.x - boxW / 2;
            const boxY = pos.y + cand.radius + 4;

            const box = {
                x: boxX - padding,
                y: boxY - padding,
                w: boxW + (padding * 2),
                h: boxH + (padding * 2)
            };

            // Test collision against all already placed label bounding boxes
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
                if (collides) return; // Discard to avoid overlay!
            }

            placedBoxes.push(box);

            // Draw pill background
            ctx.save();
            drawRoundRect(ctx, boxX, boxY, boxW, boxH, 4);

            if (isSel) {
                ctx.fillStyle = isDark ? "rgba(30, 58, 138, 0.92)" : "rgba(239, 246, 255, 0.95)";
                ctx.strokeStyle = "#3b82f6";
                ctx.lineWidth = 1.5;
            } else if (cand.isInbound) {
                ctx.fillStyle = isDark ? "rgba(120, 53, 15, 0.88)" : "rgba(254, 243, 199, 0.95)";
                ctx.strokeStyle = "#f59e0b";
                ctx.lineWidth = 1.2;
            } else if (cand.isOutbound) {
                ctx.fillStyle = isDark ? "rgba(12, 74, 110, 0.88)" : "rgba(224, 242, 254, 0.95)";
                ctx.strokeStyle = "#0284c7";
                ctx.lineWidth = 1.2;
            } else {
                ctx.fillStyle = isDark ? "rgba(17, 24, 39, 0.85)" : "rgba(255, 255, 255, 0.92)";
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
                ctx.fillText(subText, pos.x, boxY + 22);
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
                    const r = (5.0 + 2.5 * Math.sqrt(n.in_degree)) * state.zoom + 6;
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
                        const r = (5.0 + 2.5 * Math.sqrt(n.in_degree)) * state.zoom + 8;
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
                const r = (5.0 + 2.5 * Math.sqrt(n.in_degree)) * state.zoom + 8;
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

            const zoomFactor = e.deltaY < 0 ? 1.12 : 0.89;
            const newZoom = Math.max(0.1, Math.min(4.0, state.zoom * zoomFactor));

            state.panX = mx - (mx - state.panX) * (newZoom / state.zoom);
            state.panY = my - (my - state.panY) * (newZoom / state.zoom);
            state.zoom = newZoom;
            draw();
        }, { passive: false });

        window.addEventListener('resize', resizeCanvas);
    }

    window.__refGraph = {
        resetView: function() {
            const parent = canvas.parentElement;
            state.panX = parent ? parent.clientWidth / 2 : 500;
            state.panY = parent ? parent.clientHeight / 2 : 400;
            state.zoom = 0.42;
            draw();
        },
        focusSelected: function() {
            if (!selectedId || !nodeMap.has(selectedId)) return;
            const n = nodeMap.get(selectedId);
            const parent = canvas.parentElement;
            const cx = parent ? parent.clientWidth / 2 : 500;
            const cy = parent ? parent.clientHeight / 2 : 400;
            state.zoom = 1.0;
            state.panX = cx - (n.x * state.zoom);
            state.panY = cy - (n.y * state.zoom);
            draw();
        }
    };

    resizeCanvas();
};
