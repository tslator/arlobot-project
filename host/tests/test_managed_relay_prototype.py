"""Experiments on the isolated managed-relay model, not the live bridge."""

import pytest
from arlobot.gen import codec
from arlobot.link import LinkClient
from bridge_fakes import FakeTransport, status_bytes
from managed_relay_prototype import Broker, Phase, Rejected


def connected_broker() -> Broker:
    broker = Broker()
    broker.connect("ros")
    broker.connect("tui")
    return broker


def finish_acquisition(broker: Broker) -> None:
    assert broker.inflight is not None
    broker.complete(broker.inflight.token, success=True)
    broker.status(idle=True)


def test_transfer_waits_for_inflight_and_fresh_idle() -> None:
    broker = connected_broker()
    broker.acquire("ros", confirmed=True)
    finish_acquisition(broker)
    broker.submit("ros", "slow-save")
    slow = broker.inflight
    assert slow is not None
    broker.acquire("tui", confirmed=True)
    assert broker.phase is Phase.DRAINING
    with pytest.raises(Rejected, match="not the owner"):
        broker.submit("ros", "late-motion")
    broker.status(idle=True)
    assert broker.owner is None
    broker.complete(slow.token, success=True)
    assert broker.inflight is not None and broker.inflight.kind == "hello"
    broker.status(idle=True)
    assert broker.owner is None
    finish_acquisition(broker)
    assert broker.owner == "tui"
    assert ("ros", "slow-save", "ok") in broker.results
    assert ("tui", "acquire", "ok") in broker.results


def test_estop_from_observer_precedes_queued_transfer() -> None:
    broker = connected_broker()
    broker.acquire("ros", confirmed=True)
    finish_acquisition(broker)
    broker.submit("ros", "slow-save")
    slow = broker.inflight
    assert slow is not None
    broker.acquire("tui", confirmed=True)
    broker.estop("tui", "stop")
    assert broker.inflight == slow
    broker.complete(slow.token, success=True)
    assert broker.inflight is not None and broker.inflight.kind == "estop"
    broker.complete(broker.inflight.token, success=True)
    assert broker.inflight is not None and broker.inflight.kind == "hello"


def test_link_loss_revokes_and_never_replays() -> None:
    broker = connected_broker()
    broker.acquire("tui", confirmed=True)
    finish_acquisition(broker)
    broker.submit("tui", "move")
    command = broker.inflight
    assert command is not None
    broker.link_lost()
    broker.reconnect()
    assert broker.owner is None and broker.inflight is None
    with pytest.raises(Rejected, match="unexpected MCU response"):
        broker.complete(command.token, success=True)
    with pytest.raises(Rejected, match="not the owner"):
        broker.submit("tui", "move-again")
    assert ("tui", "move", "link lost") in broker.results


def test_confirmation_and_failed_hello_never_grant_control() -> None:
    broker = connected_broker()
    with pytest.raises(Rejected, match="not confirmed"):
        broker.acquire("tui", confirmed=False)
    assert not broker.sent
    broker.acquire("tui", confirmed=True)
    assert broker.inflight is not None
    broker.complete(broker.inflight.token, success=False)
    broker.status(idle=True)
    assert broker.owner is None
    assert ("tui", "acquire", "failed") in broker.results


def test_cancelled_takeover_preserves_current_owner() -> None:
    broker = connected_broker()
    broker.acquire("ros", confirmed=True)
    finish_acquisition(broker)
    with pytest.raises(Rejected, match="not confirmed"):
        broker.acquire("tui", confirmed=False)
    assert broker.owner == "ros"
    broker.submit("ros", "move")


def test_idle_during_estop_does_not_grant_control() -> None:
    broker = connected_broker()
    broker.acquire("tui", confirmed=True)
    assert broker.inflight is not None
    broker.complete(broker.inflight.token, success=True)
    broker.estop("ros", "stop")
    broker.status(idle=True)
    assert broker.owner is None
    assert broker.inflight is not None
    broker.complete(broker.inflight.token, success=True)
    broker.status(idle=True)
    assert broker.owner == "tui"


def test_fake_wire_hello_and_status_drive_the_model() -> None:
    broker = connected_broker()
    transport = FakeTransport()
    link = LinkClient(transport)
    broker.acquire("tui", confirmed=True)
    broker.status(idle=True)
    assert broker.owner is None
    link.hello()
    assert broker.inflight is not None
    broker.complete(broker.inflight.token, success=True)
    transport.script.append(status_bytes(mode=int(codec.Mode.IDLE)))
    frames = link.poll()
    for frame in frames:
        if frame.msg_id == int(codec.MsgId.STATUS):
            broker.status(idle=codec.status_decode(frame.body).mode == codec.Mode.IDLE)
    assert broker.owner == "tui"


def test_disconnect_during_hello_cannot_grant_control() -> None:
    broker = connected_broker()
    broker.acquire("tui", confirmed=True)
    hello = broker.inflight
    assert hello is not None
    broker.disconnect("tui")
    broker.acquire("ros", confirmed=True)
    broker.complete(hello.token, success=True)
    assert broker.inflight is not None and broker.inflight.kind == "hello"
    broker.status(idle=True)
    assert broker.owner is None
    finish_acquisition(broker)
    assert broker.owner == "ros"
