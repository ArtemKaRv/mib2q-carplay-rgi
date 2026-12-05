//! iAP2 link over the paired AirPlay event/control channels. Its lifetime
//! follows the SI child and AirPlay transport, independently of RFCOMM.
use crate::{
    BridgeFrame, BridgeLink, MAX_DATA, TYPE_CONNECTED, TYPE_DATA, drain_control,
    control::{AuthProvider, Config, ControlMachine, CsmReader},
    receiver_control::{LoopbackReceiverControl, ReceiverControl},
};
use std::{io, time::{Duration, Instant}};

type Auth = Box<dyn AuthProvider + Send>;

pub struct WifiIap2 {
    config: Config,
    auth: Box<dyn Fn() -> Auth + Send>,
    current: Option<Session>,
    last_poll: Instant,
    last_exchange: Instant,
}

struct Session {
    child: u32,
    generation: u32,
    cookie: u64,
    started: Instant,
    link: BridgeLink,
    control: Option<ControlMachine<Auth>>,
    reader: CsmReader,
    pending: Option<BridgeFrame>,
    identification: Option<Vec<u8>>,
    ready: bool,
    stopped: bool,
    diagnostics: u8,
}

impl WifiIap2 {
    pub fn new(config: Config, auth: impl Fn() -> Auth + Send + 'static) -> Self {
        Self {
            config, auth: Box::new(auth), current: None,
            last_poll: Instant::now() - Duration::from_millis(100),
            last_exchange: Instant::now(),
        }
    }

    pub(crate) fn tick(&mut self, target: Option<(&mut LoopbackReceiverControl, u32, u32)>) -> bool {
        let Some((receiver, child, generation)) = target else {
            self.current = None;
            return false;
        };
        if self.current.as_ref().is_some_and(|s| s.child != child || s.generation != generation) {
            self.current = None;
        }
        if self.last_poll.elapsed() < Duration::from_millis(25) {
            return self.current.as_ref().is_some_and(|s| s.ready);
        }
        self.last_poll = Instant::now();
        let (cookie, bytes) = self.current.as_ref().map_or((0, &[][..]), |s|
            (s.cookie, s.pending.as_ref().map_or(&[], |f| f.data.as_slice())));
        let reply = match receiver.tunnel_exchange(generation, cookie, bytes) {
            Ok(reply) => {
                self.last_exchange = Instant::now();
                reply
            }
            Err(_) => {
                if self.last_exchange.elapsed() >= Duration::from_secs(1) {
                    self.current = None;
                }
                return self.current.as_ref().is_some_and(|s| s.ready);
            }
        };
        if reply.cookie == 0 {
            self.current = None;
            return false;
        }
        if reply.cookie != cookie ||
           (self.current.as_ref().is_some_and(|s| s.stopped) && reply.data.starts_with(&iap2_link::IAP2_MARKER)) {
            let mut link = BridgeLink::default();
            link.handle(BridgeFrame { kind: TYPE_CONNECTED, generation, data: Vec::new() }, 0);
            link.limit_incoming_packet((MAX_DATA + 10) as u16);
            self.current = Some(Session {
                child, generation, cookie: reply.cookie, started: Instant::now(), link,
                control: Some(ControlMachine::new(self.config.clone(), (self.auth)())),
                reader: CsmReader::default(), pending: None, identification: None,
                ready: false, stopped: false, diagnostics: 0,
            });
            eprintln!("[wifi-iap2] event link starting for SI child {child}");
        }
        let session = self.current.as_mut().unwrap();
        if session.stopped { return false; }
        if reply.sent { session.pending = None; }
        if let Err(error) = session.step(receiver, reply.data) {
            eprintln!("[wifi-iap2] {error}");
            session.stopped = true;
            session.ready = false;
            session.pending = None;
        }
        session.ready
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::control::UnavailableAuth;
    use std::{io::{Read, Write}, net::{SocketAddr, TcpListener}};

    #[test]
    fn event_link_probe_is_bound_to_child_and_transport() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let SocketAddr::V4(address) = listener.local_addr().unwrap() else { unreachable!() };
        let bridge = std::thread::spawn(move || {
            for (expected, selected, marker) in [(0u64, 17u64, false), (17, 18, true), (0, 19, false)] {
                let (mut sock, _) = listener.accept().unwrap();
                let mut request = [0; 34];
                sock.read_exact(&mut request).unwrap();
                assert_eq!(&request[..6], b"CPRX\x03\x0b");
                assert_eq!(&request[8..12], &7u32.to_le_bytes());
                assert_eq!(&request[16..24], &42u64.to_le_bytes());
                assert_eq!(&request[24..28], &9u32.to_le_bytes());
                let mut payload = vec![0; u16::from_le_bytes(request[32..].try_into().unwrap()) as usize];
                sock.read_exact(&mut payload).unwrap();
                assert_eq!(&payload[..8], &expected.to_le_bytes());
                assert_eq!(&payload[8..], if marker { &iap2_link::IAP2_MARKER[..] } else { &[] });
                let mut response = b"CPRA\x02\x00\x00\x00".to_vec();
                response.extend_from_slice(&selected.to_le_bytes());
                response.extend_from_slice(&[0; 3]);
                sock.write_all(&response).unwrap();
            }
        });
        let mut control = LoopbackReceiverControl::new(5000).unwrap();
        control.test_endpoint(address);
        control.bind_si(42, 9);
        let mut tunnel = WifiIap2::new(crate::control::tests::config(), || Box::new(UnavailableAuth));
        for (child, cookie) in [(31, 17), (31, 18), (32, 19)] {
            tunnel.last_poll = Instant::now() - Duration::from_millis(30);
            assert!(!tunnel.tick(Some((&mut control, child, 7))));
            assert_eq!(tunnel.current.as_ref().unwrap().cookie, cookie);
        }
        assert!(!tunnel.tick(None));
        assert!(tunnel.current.is_none());
        bridge.join().unwrap();
    }
}

impl Session {
    fn step(&mut self, receiver: &mut LoopbackReceiverControl, data: Vec<u8>) -> io::Result<()> {
        let now = self.started.elapsed().as_millis() as u64;
        if !data.is_empty() {
            self.link.handle(BridgeFrame { kind: TYPE_DATA, generation: self.generation, data }, now);
        }
        self.link.advance(now);
        // CarPlayStartSession belongs to Bluetooth bootstrap. The paired
        // AirPlay session already owns the video, audio and native SI lease.
        let _ = drain_control(&mut self.link, &mut self.control, &mut self.reader, now)?;
        if self.link.dead() || (!self.ready && now >= 8000) {
            return Err(io::Error::other("event link ended before or during feature delivery"));
        }
        let control = self.control.as_mut().unwrap();
        if let Some(frame) = control.take_identification() {
            self.identification = Some(frame);
        }
        if let Some(frame) = &self.identification {
            match receiver.semantic(self.generation, 0, frame) {
                Ok(()) => {
                    self.identification = None;
                    self.ready = true;
                    eprintln!("[wifi-iap2] MFi authenticated and cluster subscriptions reattached");
                }
                Err(error) if matches!(error.kind(), io::ErrorKind::NotConnected | io::ErrorKind::WouldBlock) => {}
                Err(error) => return Err(error),
            }
        }
        if self.ready {
            while let Some(frame) = control.take_semantic() {
                receiver.semantic(self.generation, 1, &frame)?;
                let id = crate::control::message_id(&frame).map_err(io::Error::other)?;
                let category = match id {
                    0x4155 => 1,
                    0x5201 | 0x5202 | 0x5204 => 2,
                    _ => 0,
                };
                if category != 0 && self.diagnostics & category == 0 {
                    eprintln!("[wifi-iap2] first cluster feature message {id:#06x}");
                    self.diagnostics |= category;
                }
            }
            while let Some(frame) = control.take_metadata() {
                if let Err(error) = receiver.now_playing(self.generation, &frame) {
                    if self.diagnostics & 4 == 0 {
                        eprintln!("[wifi-iap2] native Now Playing: {error}");
                        self.diagnostics |= 4;
                    }
                }
            }
            while let Some(frame) = self.link.next_file() {
                let (forward, mut replies) = self.link.transfers.accept(&frame);
                if forward {
                    let id = frame[0];
                    if let Err(error) = receiver.semantic(self.generation, 2, &frame) {
                        eprintln!("[wifi-iap2] native artwork transfer: {error}");
                        self.link.transfers.cancel(id);
                        replies.retain(|reply| reply[0] != id);
                        replies.push([id, 2]);
                    } else if self.diagnostics & 8 == 0 {
                        eprintln!("[wifi-iap2] first native artwork frame");
                        self.diagnostics |= 8;
                    }
                }
                if let Some(engine) = &mut self.link.engine {
                    if let Some(session) = engine.file_transfer_session() {
                        for reply in replies { engine.send(session, reply.to_vec(), now); }
                    }
                }
                self.link.drain_engine();
            }
            if let Some(frame) = receiver.semantic_outgoing(self.generation)? {
                self.link.send_control(frame, now)?;
            }
        }
        if self.pending.is_none() { self.pending = self.link.next_outbound(); }
        Ok(())
    }
}
