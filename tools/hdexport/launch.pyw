"""Start the installer without a console and report startup errors."""
import runpy
import sys
from pathlib import Path
from tkinter import messagebox

try:
    wizard = Path(__file__).resolve().with_name('wizard.py')
    sys.argv[0] = str(wizard)
    runpy.run_path(str(wizard), run_name='__main__')
except Exception as exc:
    messagebox.showerror('Half Luck installer', f'The installer could not start.\n\n{exc}')
    sys.exit(1)
