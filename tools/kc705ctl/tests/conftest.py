import os
import random
import subprocess
import sys
import time

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
SIM = os.environ.get("KC705_SIM", os.path.join(HERE, "..", "..", "..", "build", "kc705-sim"))


@pytest.fixture
def sim():
    """kc705-sim on random local ports; yields the CLI connection arguments."""
    if not os.path.exists(SIM):
        pytest.skip(f"kc705-sim not built ({SIM})")
    ctrl = random.randrange(20000, 60000, 2)
    p = subprocess.Popen([SIM, f"--ctrl_port={ctrl}", f"--data_port={ctrl + 1}", "--profile=sim_1m92", "--speed=4"],
                         stdout=subprocess.DEVNULL)
    time.sleep(0.3)
    yield ["--addr", "127.0.0.1", "--ctrl-port", str(ctrl), "--data-port", str(ctrl + 1)]
    p.terminate()
    p.wait()
