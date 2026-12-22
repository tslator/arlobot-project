"""Smoke tests for the arlobot packaging skeleton (bead workspace-6zf.1.3)."""

from importlib.metadata import distribution


def test_arlobot_imports() -> None:
    import arlobot

    assert arlobot.__version__


def test_arlo_entry_point_exists_and_runs() -> None:
    dist = distribution("arlobot")
    assert dist.metadata["Requires-Python"] == ">=3.10"

    entry_points = [
        ep
        for ep in dist.entry_points.select(group="console_scripts")
        if ep.name == "arlo"
    ]
    assert len(entry_points) == 1

    main = entry_points[0].load()
    # The real CLI (bead arlobot-ehu.3) replaced the stub: a verb with no
    # --tcp/--port connect spec is a precondition failure (exit class 5,
    # cal §9). Passing explicit argv also keeps pytest's own argv out of
    # the parser.
    assert main(["hello"]) == 5
