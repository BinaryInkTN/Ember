#ifdef __EMSCRIPTEN__

#include "media_io.h"
#include "webrtc_engine.h"

#include <emscripten.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct AromaWebRtc {
    int handle;
    char base_url[256];
    char token[256];
    int self_user_id;
};

struct MediaIo {
    AromaWebRtc *rtc;
    bool running;
    bool muted;
    bool deafened;
    bool camera_enabled;
};

EM_JS(int, aroma_web_rtc_init_instance, (const char *base_url_ptr, const char *token_ptr, int self_uid), {
    if (!window.__aromaWebRtc) {
        window.__aromaWebRtc = { nextId: 1, map: new Map() };
    }
    var mgr = window.__aromaWebRtc;
    var id = mgr.nextId++;
    var inst = {
        id: id,
        baseUrl: base_url_ptr ? UTF8ToString(base_url_ptr).replace(/[/]+$/, "") : "",
        token: token_ptr ? UTF8ToString(token_ptr) : "",
        selfUserId: self_uid | 0,
        p2pMode: base_url_ptr ? UTF8ToString(base_url_ptr).indexOf("p2p://") === 0 : false,
        ws: null,
        wsConnected: false,
        wsReconnectTimer: null,
        hbTimer: null,
        statsTimer: null,
        destroyed: false,
        events: [],
        inVoice: false,
        channelId: 0,
        iceServers: [{ urls: ["stun:stun.l.google.com:19302"] }],
        peers: new Map(),
        muted: false,
        deafened: false,
        cameraEnabled: false,
        localAudioStream: null,
        localVideoStream: null,
        localVideoEl: null,
        localSeq: 0,
        localLastSampleMs: 0,
        remoteSeq: 0,
        remoteLastSampleMs: 0,
        captureCanvas: null,
        captureCtx: null,
        audioCtx: null,
        localAnalyser: null,
        localAnalyserBuf: null,
        audioDeviceAvailable: false,
        stats: {
            audioTx: 0,
            audioRx: 0,
            videoTx: 0,
            videoRx: 0,
            signalsSent: 0,
            signalsReceived: 0
        },
        pushEvent: function(type, ch, g, uid, state, text) {
            if (inst.events.length >= 256) inst.events.shift();
            inst.events.push({
                type: type | 0,
                channelId: ch | 0,
                guildId: g | 0,
                userId: uid | 0,
                state: state | 0,
                text: text ? String(text).slice(0, 63) : ""
            });
        }
    };

    inst.ensureAudioCtx = function() {
        try {
            if (!inst.audioCtx && (window.AudioContext || window.webkitAudioContext)) {
                var AC = window.AudioContext || window.webkitAudioContext;
                inst.audioCtx = new AC();
            }
            if (inst.audioCtx && inst.audioCtx.state === "suspended") {
                inst.audioCtx.resume().catch(function() {});
            }
        } catch (e) {}
        return inst.audioCtx;
    };

    inst.ensureCanvas = function() {
        if (!inst.captureCanvas && typeof document !== "undefined") {
            var c = document.createElement("canvas");
            c.width = 320;
            c.height = 240;
            inst.captureCanvas = c;
            inst.captureCtx = c.getContext("2d", { willReadFrequently: true });
        }
        return inst.captureCtx;
    };

    inst.sendSignal = function(targetUserId, channelId, sigType, sdp, candidate) {
        var body = {
            targetUserId: targetUserId | 0,
            channelId: channelId | 0,
            type: sigType
        };
        if (sdp) body.sdp = sdp;
        if (candidate) body.candidate = candidate;
        inst.stats.signalsSent++;
        if (inst.ws && inst.ws.readyState === 1) {
            try {
                inst.ws.send(JSON.stringify({ op: 4, d: body }));
                return;
            } catch (e) {}
        }
        if (inst.baseUrl && inst.token) {
            fetch(inst.baseUrl + "/api/voice/signals", {
                method: "POST",
                headers: {
                    "Content-Type": "application/json",
                    "Authorization": "Bearer " + inst.token
                },
                body: JSON.stringify(body)
            }).catch(function() {});
        }
    };

    inst.createPeer = function(p) {
        var uid = p.userId | 0;
        if (!uid || uid === inst.selfUserId) return null;
        var RTCPC = window.RTCPeerConnection || window.webkitRTCPeerConnection;
        if (!RTCPC) return null;
        var pc = new RTCPC({ iceServers: inst.iceServers });
        var peer = {
            userId: uid,
            sessionId: p.sessionId ? String(p.sessionId) : "",
            displayName: (p.user && p.user.displayName) ? String(p.user.displayName) : ("User " + uid),
            pc: pc,
            pendingCandidates: [],
            connState: 0,
            hasAudio: false,
            hasVideo: false,
            selfMute: !!p.selfMute,
            selfDeaf: !!p.selfDeaf,
            videoEnabled: !!p.video,
            audioRxPackets: 0,
            videoRxPackets: 0,
            audioEl: null,
            remoteVideoEl: null,
            remoteStream: new MediaStream(),
            analyser: null,
            analyserBuf: null
        };

        if (inst.localAudioStream) {
            inst.localAudioStream.getAudioTracks().forEach(function(tr) {
                tr.enabled = !inst.muted;
                pc.addTrack(tr, inst.localAudioStream);
            });
        } else {
            try { pc.addTransceiver("audio", { direction: "recvonly" }); } catch (e) {}
        }
        if (inst.localVideoStream && inst.cameraEnabled) {
            inst.localVideoStream.getVideoTracks().forEach(function(tr) {
                tr.enabled = true;
                pc.addTrack(tr, inst.localVideoStream);
            });
        } else {
            try { pc.addTransceiver("video", { direction: "recvonly" }); } catch (e) {}
        }

        pc.onicecandidate = function(ev) {
            if (ev.candidate && inst.inVoice) {
                inst.sendSignal(uid, inst.channelId, "ice-candidate", null, ev.candidate.toJSON ? ev.candidate.toJSON() : ev.candidate);
            }
        };

        pc.onconnectionstatechange = function() {
            var s = pc.connectionState;
            var code = 0;
            if (s === "connected") code = 1;
            else if (s === "failed" || s === "disconnected") code = 2;
            else if (s === "closed") code = 3;
            peer.connState = code;
            inst.pushEvent(9, inst.channelId, 0, uid, code, peer.displayName);
        };

        pc.ontrack = function(ev) {
            var track = ev.track;
            if (!track) return;
            try { peer.remoteStream.addTrack(track); } catch (e) {}
            if (track.kind === "audio") {
                peer.hasAudio = true;
                if (typeof document !== "undefined" && !peer.audioEl) {
                    var a = document.createElement("audio");
                    a.autoplay = true;
                    a.playsInline = true;
                    a.muted = !!inst.deafened;
                    a.srcObject = peer.remoteStream;
                    peer.audioEl = a;
                    a.play().catch(function() {});
                }
                var actx = inst.ensureAudioCtx();
                if (actx && !peer.analyser) {
                    try {
                        var src = actx.createMediaStreamSource(new MediaStream([track]));
                        var an = actx.createAnalyser();
                        an.fftSize = 256;
                        src.connect(an);
                        peer.analyser = an;
                        peer.analyserBuf = new Uint8Array(an.frequencyBinCount);
                    } catch (e) {}
                }
            } else if (track.kind === "video") {
                peer.hasVideo = true;
                if (typeof document !== "undefined" && !peer.remoteVideoEl) {
                    var v = document.createElement("video");
                    v.autoplay = true;
                    v.muted = true;
                    v.playsInline = true;
                    v.srcObject = peer.remoteStream;
                    peer.remoteVideoEl = v;
                    v.play().catch(function() {});
                }
            }
        };

        inst.peers.set(uid, peer);
        return peer;
    };

    inst.sendOfferToPeer = function(peer) {
        if (!peer || !peer.pc || peer.pc.signalingState !== "stable") return;
        peer.pc.createOffer().then(function(offer) {
            return peer.pc.setLocalDescription(offer).then(function() {
                inst.sendSignal(peer.userId, inst.channelId, "offer", peer.pc.localDescription.toJSON ? peer.pc.localDescription.toJSON() : peer.pc.localDescription, null);
            });
        }).catch(function() {});
    };

    inst.handleIncomingSignal = function(sig) {
        if (!inst.inVoice || !sig) return;
        var cid = sig.channelId | 0;
        if (cid !== 0 && cid !== inst.channelId) return;
        var fromUid = sig.fromUserId | 0;
        if (fromUid <= 0 || fromUid === inst.selfUserId) return;
        inst.stats.signalsReceived++;
        inst.pushEvent(10, inst.channelId, 0, fromUid, 0, sig.type || "");
        var peer = inst.peers.get(fromUid);
        if (!peer) {
            peer = inst.createPeer({ userId: fromUid });
            if (!peer) return;
        }
        var sigType = sig.type || "";
        var pc = peer.pc;
        if (sigType === "offer" && sig.sdp) {
            if (pc.signalingState !== "stable" && inst.selfUserId > fromUid) return;
            pc.setRemoteDescription(new RTCSessionDescription(sig.sdp)).then(function() {
                var queued = peer.pendingCandidates.splice(0, peer.pendingCandidates.length);
                var pChain = Promise.resolve();
                queued.forEach(function(cand) {
                    pChain = pChain.then(function() {
                        return pc.addIceCandidate(new RTCIceCandidate(cand)).catch(function() {});
                    });
                });
                return pChain;
            }).then(function() {
                return pc.createAnswer();
            }).then(function(answer) {
                return pc.setLocalDescription(answer).then(function() {
                    inst.sendSignal(fromUid, inst.channelId, "answer", pc.localDescription.toJSON ? pc.localDescription.toJSON() : pc.localDescription, null);
                });
            }).catch(function() {});
        } else if (sigType === "answer" && sig.sdp) {
            if (pc.signalingState !== "have-local-offer") return;
            pc.setRemoteDescription(new RTCSessionDescription(sig.sdp)).then(function() {
                var queued = peer.pendingCandidates.splice(0, peer.pendingCandidates.length);
                queued.forEach(function(cand) {
                    pc.addIceCandidate(new RTCIceCandidate(cand)).catch(function() {});
                });
            }).catch(function() {});
        } else if (sigType === "ice-candidate" && sig.candidate) {
            if (pc.remoteDescription) {
                pc.addIceCandidate(new RTCIceCandidate(sig.candidate)).catch(function() {});
            } else {
                peer.pendingCandidates.push(sig.candidate);
            }
        }
    };

    inst.syncParticipants = function(participants) {
        if (!inst.inVoice || !Array.isArray(participants)) return;
        var activeIds = new Set();
        participants.forEach(function(p) {
            var uid = p.userId | 0;
            if (!uid || uid === inst.selfUserId) return;
            activeIds.add(uid);
            var existing = inst.peers.get(uid);
            var recreate = false;
            if (existing) {
                existing.selfMute = !!p.selfMute;
                existing.selfDeaf = !!p.selfDeaf;
                existing.videoEnabled = !!p.video;
                if (p.user && p.user.displayName) existing.displayName = String(p.user.displayName);
                if (p.sessionId && existing.sessionId && String(p.sessionId) !== existing.sessionId) {
                    recreate = true;
                }
            } else {
                recreate = true;
            }
            if (recreate) {
                if (existing) {
                    try { existing.pc.close(); } catch (e) {}
                    if (existing.audioEl) { try { existing.audioEl.srcObject = null; } catch (e) {} }
                    inst.peers.delete(uid);
                }
                var peer = inst.createPeer(p);
                if (peer && inst.selfUserId > uid) {
                    inst.sendOfferToPeer(peer);
                }
            }
        });
        Array.from(inst.peers.keys()).forEach(function(uid) {
            if (!activeIds.has(uid)) {
                var old = inst.peers.get(uid);
                if (old) {
                    try { old.pc.close(); } catch (e) {}
                    if (old.audioEl) { try { old.audioEl.srcObject = null; } catch (e) {} }
                }
                inst.peers.delete(uid);
            }
        });
    };

    inst.connectGateway = function() {
        if (inst.destroyed) return;
        if (inst.p2pMode) {
            inst.wsConnected = false;
            return;
        }
        if (inst.wsReconnectTimer) { clearTimeout(inst.wsReconnectTimer); inst.wsReconnectTimer = null; }
        if (inst.hbTimer) { clearInterval(inst.hbTimer); inst.hbTimer = null; }
        if (inst.ws) {
            try { inst.ws.onclose = null; inst.ws.close(); } catch (e) {}
            inst.ws = null;
        }
        inst.wsConnected = false;
        if (!inst.baseUrl || !inst.token) return;
        var wsUrl = inst.baseUrl.replace(/^http:/i, "ws:").replace(/^https:/i, "wss:") +
                    "/api/gateway?token=" + encodeURIComponent(inst.token);
        try {
            var ws = new WebSocket(wsUrl);
            inst.ws = ws;
            ws.onmessage = function(ev) {
                var msg;
                try { msg = JSON.parse(ev.data); } catch (e) { return; }
                var op = msg.op;
                if (op === 10) {
                    var interval = (msg.d && msg.d.heartbeatInterval) ? Math.max(5000, msg.d.heartbeatInterval) : 40000;
                    try { ws.send(JSON.stringify({ op: 2, d: { token: inst.token } })); } catch (e) {}
                    if (inst.hbTimer) clearInterval(inst.hbTimer);
                    inst.hbTimer = setInterval(function() {
                        if (ws.readyState === 1) {
                            try { ws.send(JSON.stringify({ op: 1 })); } catch (e) {}
                        }
                    }, interval);
                } else if (op === 0) {
                    var t = msg.t || "";
                    var d = msg.d || {};
                    if (t === "READY") {
                        inst.wsConnected = true;
                        inst.pushEvent(1, 0, 0, 0, 1, "");
                    } else if (t === "MESSAGE_CREATE") {
                        inst.pushEvent(2, d.channelId | 0, 0, 0, 0, "");
                    } else if (t === "MESSAGE_UPDATE") {
                        inst.pushEvent(3, d.channelId | 0, 0, 0, 0, "");
                    } else if (t === "MESSAGE_DELETE") {
                        inst.pushEvent(4, d.channelId | 0, 0, 0, 0, "");
                    } else if (t === "TYPING_START") {
                        inst.pushEvent(5, d.channelId | 0, 0, d.userId | 0, 0, d.displayName || "");
                    } else if (t === "PRESENCE_UPDATE") {
                        inst.pushEvent(6, 0, 0, d.userId | 0, 0, d.presence || "");
                    } else if (t === "CHANNEL_CREATE" || t === "CHANNEL_UPDATE" || t === "CHANNEL_DELETE") {
                        inst.pushEvent(8, d.id | 0, d.guildId | 0, 0, 0, t);
                    } else if (t === "VOICE_STATE_UPDATE") {
                        inst.pushEvent(7, d.channelId | 0, 0, d.userId | 0, d.action === "leave" ? 0 : 1, d.action || "");
                        if (inst.inVoice && (d.channelId | 0) === inst.channelId && Array.isArray(d.participants)) {
                            inst.syncParticipants(d.participants);
                        }
                    } else if (t === "VOICE_SIGNAL") {
                        inst.handleIncomingSignal(d);
                    }
                }
            };
            ws.onclose = function() {
                inst.wsConnected = false;
                if (inst.hbTimer) { clearInterval(inst.hbTimer); inst.hbTimer = null; }
                if (!inst.destroyed) {
                    inst.wsReconnectTimer = setTimeout(inst.connectGateway, 2000);
                }
            };
            ws.onerror = function() {
                inst.wsConnected = false;
            };
        } catch (e) {
            inst.wsConnected = false;
        }
    };

    mgr.map.set(id, inst);
    inst.connectGateway();
    return id;
});

EM_JS(void, aroma_web_rtc_destroy_instance, (int handle), {
    var mgr = window.__aromaWebRtc;
    if (!mgr) return;
    var inst = mgr.map.get(handle);
    if (!inst) return;
    inst.destroyed = true;
    if (inst.wsReconnectTimer) clearTimeout(inst.wsReconnectTimer);
    if (inst.hbTimer) clearInterval(inst.hbTimer);
    if (inst.statsTimer) clearInterval(inst.statsTimer);
    if (inst.ws) { try { inst.ws.close(); } catch (e) {} }
    inst.peers.forEach(function(peer) {
        try { peer.pc.close(); } catch (e) {}
        if (peer.audioEl) { try { peer.audioEl.srcObject = null; } catch (e) {} }
    });
    inst.peers.clear();
    if (inst.localAudioStream) inst.localAudioStream.getTracks().forEach(function(t) { t.stop(); });
    if (inst.localVideoStream) inst.localVideoStream.getTracks().forEach(function(t) { t.stop(); });
    mgr.map.delete(handle);
});

EM_JS(void, aroma_web_rtc_set_auth_js, (int handle, const char *base_url_ptr, const char *token_ptr, int self_uid), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    var newBase = base_url_ptr ? UTF8ToString(base_url_ptr).replace(/[/]+$/, "") : "";
    var newTok = token_ptr ? UTF8ToString(token_ptr) : "";
    var changed = (newBase !== inst.baseUrl) || (newTok !== inst.token) || ((self_uid | 0) !== inst.selfUserId);
    inst.baseUrl = newBase;
    inst.token = newTok;
    inst.selfUserId = self_uid | 0;
    inst.p2pMode = newBase.indexOf("p2p://") === 0;
    if (changed) {
        if (inst.p2pMode) {
            if (inst.wsReconnectTimer) { clearTimeout(inst.wsReconnectTimer); inst.wsReconnectTimer = null; }
            if (inst.hbTimer) { clearInterval(inst.hbTimer); inst.hbTimer = null; }
            if (inst.ws) { try { inst.ws.onclose = null; inst.ws.close(); } catch (e) {} inst.ws = null; }
            inst.wsConnected = false;
        } else {
            inst.connectGateway();
        }
    }
});

EM_JS(int, aroma_web_rtc_join_voice_js, (int handle, int channel_id, const char *participants_ptr, const char *ice_ptr), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;

    if (inst.p2pMode) return 0;
    inst.peers.forEach(function(peer) {
        try { peer.pc.close(); } catch (e) {}
        if (peer.audioEl) { try { peer.audioEl.srcObject = null; } catch (e) {} }
    });
    inst.peers.clear();
    inst.channelId = channel_id | 0;
    inst.inVoice = true;
    try {
        var parsedIce = ice_ptr ? JSON.parse(UTF8ToString(ice_ptr)) : null;
        if (Array.isArray(parsedIce) && parsedIce.length > 0) {
            inst.iceServers = parsedIce.filter(function(s) { return s && (s.urls || s.url); });
        }
    } catch (e) {}
    if (!inst.iceServers || inst.iceServers.length === 0) {
        inst.iceServers = [{ urls: ["stun:stun.l.google.com:19302"] }];
    }
    try {
        var participants = participants_ptr ? JSON.parse(UTF8ToString(participants_ptr)) : [];
        inst.syncParticipants(participants);
    } catch (e) {}
    if (inst.statsTimer) clearInterval(inst.statsTimer);
    inst.statsTimer = setInterval(function() {
        if (!inst.inVoice) return;
        var totalAtx = 0, totalArx = 0, totalVtx = 0, totalVrx = 0;
        var promises = [];
        inst.peers.forEach(function(peer) {
            if (!peer.pc || typeof peer.pc.getStats !== "function") return;
            promises.push(peer.pc.getStats().then(function(report) {
                var pArx = 0, pVrx = 0;
                report.forEach(function(stat) {
                    if (stat.type === "outbound-rtp") {
                        if (stat.kind === "audio" || stat.mediaType === "audio") totalAtx += (stat.packetsSent | 0);
                        if (stat.kind === "video" || stat.mediaType === "video") totalVtx += (stat.packetsSent | 0);
                    } else if (stat.type === "inbound-rtp") {
                        if (stat.kind === "audio" || stat.mediaType === "audio") pArx += (stat.packetsReceived | 0);
                        if (stat.kind === "video" || stat.mediaType === "video") pVrx += (stat.packetsReceived | 0);
                    }
                });
                peer.audioRxPackets = pArx;
                peer.videoRxPackets = pVrx;
                totalArx += pArx;
                totalVrx += pVrx;
            }).catch(function() {}));
        });
        Promise.all(promises).then(function() {
            inst.stats.audioTx = totalAtx;
            inst.stats.audioRx = totalArx;
            inst.stats.videoTx = totalVtx;
            inst.stats.videoRx = totalVrx;
        });
    }, 500);
    return 1;
});

EM_JS(void, aroma_web_rtc_leave_voice_js, (int handle), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    inst.inVoice = false;
    inst.channelId = 0;
    if (inst.statsTimer) { clearInterval(inst.statsTimer); inst.statsTimer = null; }
    inst.peers.forEach(function(peer) {
        try { peer.pc.close(); } catch (e) {}
        if (peer.audioEl) { try { peer.audioEl.srcObject = null; } catch (e) {} }
    });
    inst.peers.clear();
});

EM_JS(void, aroma_web_rtc_sync_js, (int handle, const char *participants_ptr), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst || !inst.inVoice) return;
    try {
        var participants = participants_ptr ? JSON.parse(UTF8ToString(participants_ptr)) : [];
        inst.syncParticipants(participants);
    } catch (e) {}
});

EM_JS(int, aroma_web_rtc_poll_event_js,
      (int handle, int *out_type, int *out_ch, int *out_guild, int *out_uid, int *out_state,
       char *out_text, int text_cap), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst || inst.events.length === 0) return 0;
    var ev = inst.events.shift();
    HEAP32[out_type >> 2] = ev.type | 0;
    HEAP32[out_ch >> 2] = ev.channelId | 0;
    HEAP32[out_guild >> 2] = ev.guildId | 0;
    HEAP32[out_uid >> 2] = ev.userId | 0;
    HEAP32[out_state >> 2] = ev.state | 0;
    stringToUTF8(ev.text || "", out_text, text_cap);
    return 1;
});

EM_JS(int, aroma_web_rtc_get_summary_js,
      (int handle, int *out_gw, int *out_in_voice, int *out_ch, int *out_peer_count, int *out_conn_peers,
       uint32_t *out_u32), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;
    var connected = 0;
    inst.peers.forEach(function(p) { if (p.connState === 1) connected++; });
    HEAP32[out_gw >> 2] = inst.wsConnected ? 1 : 0;
    HEAP32[out_in_voice >> 2] = inst.inVoice ? 1 : 0;
    HEAP32[out_ch >> 2] = inst.channelId | 0;
    HEAP32[out_peer_count >> 2] = Math.min(16, inst.peers.size);
    HEAP32[out_conn_peers >> 2] = connected;
    var idx = out_u32 >> 2;
    HEAPU32[idx + 0] = inst.stats.audioTx >>> 0;
    HEAPU32[idx + 1] = inst.stats.audioRx >>> 0;
    HEAPU32[idx + 2] = inst.stats.videoTx >>> 0;
    HEAPU32[idx + 3] = inst.stats.videoRx >>> 0;
    HEAPU32[idx + 4] = inst.stats.signalsSent >>> 0;
    HEAPU32[idx + 5] = inst.stats.signalsReceived >>> 0;
    return 1;
});

EM_JS(int, aroma_web_rtc_get_peer_js,
      (int handle, int index, int *out_uid, char *out_name, int name_cap,
       int *out_flags, uint32_t *out_rx), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;
    var peers = Array.from(inst.peers.values());
    if (index < 0 || index >= peers.length) return 0;
    var p = peers[index];
    HEAP32[out_uid >> 2] = p.userId | 0;
    stringToUTF8(p.displayName || "", out_name, name_cap);
    var fi = out_flags >> 2;
    HEAP32[fi + 0] = p.connState | 0;
    HEAP32[fi + 1] = p.hasAudio ? 1 : 0;
    HEAP32[fi + 2] = p.hasVideo ? 1 : 0;
    HEAP32[fi + 3] = p.selfMute ? 1 : 0;
    HEAP32[fi + 4] = p.selfDeaf ? 1 : 0;
    HEAP32[fi + 5] = p.videoEnabled ? 1 : 0;
    var ri = out_rx >> 2;
    HEAPU32[ri + 0] = p.audioRxPackets >>> 0;
    HEAPU32[ri + 1] = p.videoRxPackets >>> 0;
    return 1;
});

EM_JS(void, aroma_web_media_start_js, (int handle), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    inst.ensureAudioCtx();
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) return;
    navigator.mediaDevices.getUserMedia({ audio: true, video: false }).then(function(stream) {
        if (inst.destroyed || !inst.inVoice) {
            stream.getTracks().forEach(function(t) { t.stop(); });
            return;
        }
        inst.localAudioStream = stream;
        inst.audioDeviceAvailable = true;
        var track = stream.getAudioTracks()[0];
        if (track) {
            track.enabled = !inst.muted;
            var actx = inst.ensureAudioCtx();
            if (actx) {
                try {
                    var src = actx.createMediaStreamSource(stream);
                    var an = actx.createAnalyser();
                    an.fftSize = 256;
                    src.connect(an);
                    inst.localAnalyser = an;
                    inst.localAnalyserBuf = new Uint8Array(an.frequencyBinCount);
                } catch (e) {}
            }
            inst.peers.forEach(function(peer) {
                var senders = peer.pc.getSenders();
                var audioSender = senders.find(function(s) { return s.track && s.track.kind === "audio"; });
                if (audioSender) {
                    audioSender.replaceTrack(track).catch(function() {});
                } else {
                    try { peer.pc.addTrack(track, stream); } catch (e) {}
                    if (inst.selfUserId > peer.userId) inst.sendOfferToPeer(peer);
                }
            });
        }
    }).catch(function() {
        inst.audioDeviceAvailable = false;
    });
});

EM_JS(void, aroma_web_media_stop_js, (int handle), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    if (inst.localAudioStream) {
        inst.localAudioStream.getTracks().forEach(function(t) { t.stop(); });
        inst.localAudioStream = null;
    }
    if (inst.localVideoStream) {
        inst.localVideoStream.getTracks().forEach(function(t) { t.stop(); });
        inst.localVideoStream = null;
    }
    if (inst.localVideoEl) {
        try { inst.localVideoEl.srcObject = null; } catch (e) {}
        inst.localVideoEl = null;
    }
    inst.localAnalyser = null;
    inst.localAnalyserBuf = null;
    inst.cameraEnabled = false;
});

EM_JS(void, aroma_web_media_set_muted_js, (int handle, int muted), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    inst.muted = !!muted;
    if (inst.localAudioStream) {
        inst.localAudioStream.getAudioTracks().forEach(function(t) {
            t.enabled = !inst.muted;
        });
    }
});

EM_JS(void, aroma_web_media_set_deafened_js, (int handle, int deafened), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return;
    inst.deafened = !!deafened;
    inst.peers.forEach(function(peer) {
        if (peer.audioEl) peer.audioEl.muted = !!deafened;
    });
});

EM_JS(int, aroma_web_media_set_camera_js, (int handle, int enabled), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;
    inst.cameraEnabled = !!enabled;
    if (!enabled) {
        if (inst.localVideoStream) {
            inst.localVideoStream.getTracks().forEach(function(t) { t.stop(); });
            inst.localVideoStream = null;
        }
        if (inst.localVideoEl) {
            try { inst.localVideoEl.srcObject = null; } catch (e) {}
            inst.localVideoEl = null;
        }
        inst.peers.forEach(function(peer) {
            peer.pc.getSenders().forEach(function(s) {
                if (s.track && s.track.kind === "video") s.track.enabled = false;
            });
        });
        return 0;
    }
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) return 0;
    navigator.mediaDevices.getUserMedia({ video: { width: 320, height: 240, frameRate: 15 }, audio: false }).then(function(stream) {
        if (inst.destroyed || !inst.cameraEnabled) {
            stream.getTracks().forEach(function(t) { t.stop(); });
            return;
        }
        inst.localVideoStream = stream;
        if (typeof document !== "undefined") {
            var v = document.createElement("video");
            v.autoplay = true;
            v.muted = true;
            v.playsInline = true;
            v.srcObject = stream;
            inst.localVideoEl = v;
            v.play().catch(function() {});
        }
        var track = stream.getVideoTracks()[0];
        if (track) {
            inst.peers.forEach(function(peer) {
                var vs = peer.pc.getSenders().find(function(s) { return s.track && s.track.kind === "video"; });
                if (vs) {
                    vs.replaceTrack(track).catch(function() {});
                } else {
                    try { peer.pc.addTrack(track, stream); } catch (e) {}
                    if (inst.selfUserId > peer.userId) inst.sendOfferToPeer(peer);
                }
            });
        }
    }).catch(function() {
        inst.cameraEnabled = false;
    });
    return 1;
});

EM_JS(int, aroma_web_media_audio_level_js, (int handle, int user_id), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;
    var an = null, buf = null;
    if (user_id === 0) {
        if (inst.muted) return 0;
        an = inst.localAnalyser;
        buf = inst.localAnalyserBuf;
    } else {
        if (inst.deafened) return 0;
        var peer = inst.peers.get(user_id | 0);
        if (peer) { an = peer.analyser; buf = peer.analyserBuf; }
    }
    if (!an || !buf) return 0;
    an.getByteTimeDomainData(buf);
    var sum = 0;
    for (var i = 0; i < buf.length; i++) {
        var d = (buf[i] - 128) / 128.0;
        sum += d * d;
    }
    var rms = Math.sqrt(sum / buf.length);
    return Math.min(100, Math.round(rms * 350));
});

EM_JS(int, aroma_web_media_has_audio_js, (int handle), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    return (inst && inst.audioDeviceAvailable) ? 1 : 0;
});

EM_JS(int, aroma_web_media_sample_video_js,
      (int handle, int remote, uint32_t prev_seq, uint8_t *out_rgba, int max_bytes,
       int *out_w, int *out_h, int *out_uid, uint32_t *out_seq), {
    var mgr = window.__aromaWebRtc;
    var inst = mgr && mgr.map.get(handle);
    if (!inst) return 0;
    var now = performance.now();
    var videoEl = null;
    var uid = 0;
    if (!remote) {
        if (!inst.cameraEnabled || !inst.localVideoEl) return 0;
        if (now - inst.localLastSampleMs < 60) return 0;
        videoEl = inst.localVideoEl;
    } else {
        if (now - inst.remoteLastSampleMs < 60) return 0;
        inst.peers.forEach(function(p) {
            if (!videoEl && p.remoteVideoEl && p.remoteVideoEl.readyState >= 2) {
                videoEl = p.remoteVideoEl;
                uid = p.userId | 0;
            }
        });
        if (!videoEl) return 0;
    }
    if (videoEl.readyState < 2 || !videoEl.videoWidth || !videoEl.videoHeight) return 0;
    var w = Math.min(320, videoEl.videoWidth | 0);
    var h = Math.min(240, videoEl.videoHeight | 0);
    if (w <= 0 || h <= 0 || w * h * 4 > max_bytes) return 0;
    var cctx = inst.ensureCanvas();
    if (!cctx) return 0;
    if (inst.captureCanvas.width !== w) inst.captureCanvas.width = w;
    if (inst.captureCanvas.height !== h) inst.captureCanvas.height = h;
    cctx.drawImage(videoEl, 0, 0, w, h);
    var img = cctx.getImageData(0, 0, w, h);
    HEAPU8.set(img.data, out_rgba);
    HEAP32[out_w >> 2] = w;
    HEAP32[out_h >> 2] = h;
    if (out_uid) HEAP32[out_uid >> 2] = uid;
    var nextSeq;
    if (!remote) {
        inst.localLastSampleMs = now;
        inst.localSeq = (inst.localSeq + 1) >>> 0;
        nextSeq = inst.localSeq;
    } else {
        inst.remoteLastSampleMs = now;
        inst.remoteSeq = (inst.remoteSeq + 1) >>> 0;
        nextSeq = inst.remoteSeq;
    }
    if (nextSeq <= (prev_seq >>> 0)) return 0;
    HEAPU32[out_seq >> 2] = nextSeq >>> 0;
    return 1;
});

AromaWebRtc *aroma_webrtc_create(const char *base_url, const char *token,
                                 int self_user_id)
{
    AromaWebRtc *ctx = calloc(1, sizeof(AromaWebRtc));
    if (!ctx)
        return NULL;
    if (base_url)
        snprintf(ctx->base_url, sizeof(ctx->base_url), "%s", base_url);
    if (token)
        snprintf(ctx->token, sizeof(ctx->token), "%s", token);
    ctx->self_user_id = self_user_id;
    ctx->handle = aroma_web_rtc_init_instance(ctx->base_url, ctx->token,
                                              self_user_id);
    return ctx;
}

void aroma_webrtc_destroy(AromaWebRtc *ctx)
{
    if (!ctx)
        return;
    aroma_web_rtc_destroy_instance(ctx->handle);
    free(ctx);
}

void aroma_webrtc_set_auth(AromaWebRtc *ctx, const char *base_url,
                           const char *token, int self_user_id)
{
    if (!ctx)
        return;
    if (base_url)
        snprintf(ctx->base_url, sizeof(ctx->base_url), "%s", base_url);
    if (token)
        snprintf(ctx->token, sizeof(ctx->token), "%s", token);
    ctx->self_user_id = self_user_id;
    aroma_web_rtc_set_auth_js(ctx->handle, ctx->base_url, ctx->token,
                              self_user_id);
}

bool aroma_webrtc_join_voice(AromaWebRtc *ctx, int channel_id,
                             const char *participants_json,
                             const char *ice_servers_json,
                             unsigned long long latest_signal_id)
{
    (void)latest_signal_id;
    if (!ctx || channel_id <= 0)
        return false;
    return aroma_web_rtc_join_voice_js(ctx->handle, channel_id,
                                       participants_json, ice_servers_json) != 0;
}

void aroma_webrtc_leave_voice(AromaWebRtc *ctx)
{
    if (!ctx)
        return;
    aroma_web_rtc_leave_voice_js(ctx->handle);
}

void aroma_webrtc_sync_participants(AromaWebRtc *ctx,
                                    const char *participants_json)
{
    if (!ctx)
        return;
    aroma_web_rtc_sync_js(ctx->handle, participants_json);
}

bool aroma_webrtc_push_signal(AromaWebRtc *ctx, const char *signal_json)
{
    (void)ctx;
    (void)signal_json;
    return false;
}

int aroma_webrtc_pop_outgoing_signal(AromaWebRtc *ctx, char *out_buf,
                                     size_t max_len)
{
    (void)ctx;
    (void)out_buf;
    (void)max_len;
    return 0;
}

bool aroma_webrtc_push_audio_opus(AromaWebRtc *ctx, const uint8_t *opus_data,
                                  size_t len, uint32_t duration_ms)
{
    (void)ctx;
    (void)opus_data;
    (void)len;
    (void)duration_ms;
    return false;
}

int aroma_webrtc_pop_audio_opus(AromaWebRtc *ctx, int *out_user_id,
                                 uint8_t *out_buf, size_t max_len)
{
    (void)ctx;
    (void)out_user_id;
    (void)out_buf;
    (void)max_len;
    return 0;
}

bool aroma_webrtc_push_video_vp8(AromaWebRtc *ctx, const uint8_t *vp8_data,
                                 size_t len, uint32_t duration_ms)
{
    (void)ctx;
    (void)vp8_data;
    (void)len;
    (void)duration_ms;
    return false;
}

int aroma_webrtc_pop_video_vp8(AromaWebRtc *ctx, int *out_user_id,
                                uint8_t *out_buf, size_t max_len)
{
    (void)ctx;
    (void)out_user_id;
    (void)out_buf;
    (void)max_len;
    return 0;
}

bool aroma_webrtc_poll_event(AromaWebRtc *ctx, AromaRtcEvent *out_event)
{
    if (!ctx || !out_event)
        return false;
    memset(out_event, 0, sizeof(*out_event));
    return aroma_web_rtc_poll_event_js(
               ctx->handle, &out_event->type, &out_event->channel_id,
               &out_event->guild_id, &out_event->user_id, &out_event->state,
               out_event->text, (int)sizeof(out_event->text)) != 0;
}

bool aroma_webrtc_get_stats(AromaWebRtc *ctx, AromaRtcStats *out_stats)
{
    if (!ctx || !out_stats)
        return false;
    memset(out_stats, 0, sizeof(*out_stats));
    int gw = 0, inv = 0, ch = 0, pc = 0, cp = 0;
    uint32_t u32[6] = {0};
    if (!aroma_web_rtc_get_summary_js(ctx->handle, &gw, &inv, &ch, &pc, &cp,
                                      u32))
        return false;
    out_stats->gateway_connected = gw != 0;
    out_stats->in_voice = inv != 0;
    out_stats->channel_id = ch;
    out_stats->peer_count = pc;
    out_stats->connected_peers = cp;
    out_stats->audio_tx_packets = u32[0];
    out_stats->audio_rx_packets = u32[1];
    out_stats->video_tx_packets = u32[2];
    out_stats->video_rx_packets = u32[3];
    out_stats->signals_sent = u32[4];
    out_stats->signals_received = u32[5];
    for (int i = 0; i < pc && i < AROMA_RTC_MAX_PEERS; ++i) {
        int uid = 0;
        int flags[6] = {0};
        uint32_t rx[2] = {0};
        if (aroma_web_rtc_get_peer_js(
                ctx->handle, i, &uid, out_stats->peers[i].display_name,
                (int)sizeof(out_stats->peers[i].display_name), flags, rx)) {
            out_stats->peers[i].user_id = uid;
            out_stats->peers[i].conn_state = flags[0];
            out_stats->peers[i].has_audio = flags[1] != 0;
            out_stats->peers[i].has_video = flags[2] != 0;
            out_stats->peers[i].self_mute = flags[3] != 0;
            out_stats->peers[i].self_deaf = flags[4] != 0;
            out_stats->peers[i].video_enabled = flags[5] != 0;
            out_stats->peers[i].audio_rx_packets = rx[0];
            out_stats->peers[i].video_rx_packets = rx[1];
        }
    }
    return true;
}

MediaIo *media_io_create(AromaWebRtc *rtc)
{
    if (!rtc)
        return NULL;
    MediaIo *io = calloc(1, sizeof(MediaIo));
    if (!io)
        return NULL;
    io->rtc = rtc;
    return io;
}

void media_io_destroy(MediaIo *io)
{
    if (!io)
        return;
    media_io_stop(io);
    free(io);
}

void media_io_start(MediaIo *io)
{
    if (!io || !io->rtc || io->running)
        return;
    io->running = true;
    aroma_web_media_start_js(io->rtc->handle);
}

void media_io_stop(MediaIo *io)
{
    if (!io || !io->rtc)
        return;
    io->running = false;
    io->camera_enabled = false;
    aroma_web_media_stop_js(io->rtc->handle);
}

void media_io_set_muted(MediaIo *io, bool muted)
{
    if (!io || !io->rtc)
        return;
    io->muted = muted;
    aroma_web_media_set_muted_js(io->rtc->handle, muted ? 1 : 0);
}

void media_io_set_deafened(MediaIo *io, bool deafened)
{
    if (!io || !io->rtc)
        return;
    io->deafened = deafened;
    aroma_web_media_set_deafened_js(io->rtc->handle, deafened ? 1 : 0);
}

bool media_io_set_camera_enabled(MediaIo *io, bool enabled)
{
    if (!io || !io->rtc)
        return false;
    io->camera_enabled = enabled;
    return aroma_web_media_set_camera_js(io->rtc->handle, enabled ? 1 : 0) != 0;
}

int media_io_get_local_audio_level(MediaIo *io)
{
    if (!io || !io->rtc || !io->running)
        return 0;
    return aroma_web_media_audio_level_js(io->rtc->handle, 0);
}

int media_io_get_peer_audio_level(MediaIo *io, int user_id)
{
    if (!io || !io->rtc || !io->running || user_id <= 0)
        return 0;
    return aroma_web_media_audio_level_js(io->rtc->handle, user_id);
}

bool media_io_has_audio_device(MediaIo *io)
{
    if (!io || !io->rtc)
        return false;
    return aroma_web_media_has_audio_js(io->rtc->handle) != 0;
}

bool media_io_take_local_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                     uint8_t *out_rgba, int max_bytes,
                                     int *out_w, int *out_h)
{
    if (!io || !io->rtc || !in_out_seq || !out_rgba || !out_w || !out_h)
        return false;
    uint32_t next_seq = 0;
    if (!aroma_web_media_sample_video_js(io->rtc->handle, 0,
                                         (uint32_t)(*in_out_seq), out_rgba,
                                         max_bytes, out_w, out_h, NULL,
                                         &next_seq))
        return false;
    *in_out_seq = (uint64_t)next_seq;
    return true;
}

bool media_io_take_remote_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                      int *out_user_id, uint8_t *out_rgba,
                                      int max_bytes, int *out_w, int *out_h)
{
    if (!io || !io->rtc || !in_out_seq || !out_rgba || !out_w || !out_h)
        return false;
    uint32_t next_seq = 0;
    if (!aroma_web_media_sample_video_js(io->rtc->handle, 1,
                                         (uint32_t)(*in_out_seq), out_rgba,
                                         max_bytes, out_w, out_h, out_user_id,
                                         &next_seq))
        return false;
    *in_out_seq = (uint64_t)next_seq;
    return true;
}

#endif
