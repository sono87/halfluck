Option Explicit
Dim shell, files, root, python, launcher
Set shell = CreateObject("WScript.Shell")
Set files = CreateObject("Scripting.FileSystemObject")
root = files.GetParentFolderName(WScript.ScriptFullName)
python = files.BuildPath(root, "python\pythonw.exe")
launcher = files.BuildPath(root, "tools\hdexport\launch.pyw")
If Not files.FileExists(python) Or Not files.FileExists(launcher) Then
    MsgBox "The bundled Python runtime or launcher is missing. Extract the complete installer archive again.", vbExclamation, "Half Luck installer"
    WScript.Quit 1
End If
shell.CurrentDirectory = root
shell.Run Chr(34) & python & Chr(34) & " " & Chr(34) & launcher & Chr(34), 1, False
