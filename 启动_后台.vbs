Option Explicit
Dim ws, fso, scriptDir, pyw
Set ws = CreateObject("WScript.Shell")
Set fso = CreateObject("Scripting.FileSystemObject")
scriptDir = fso.GetParentFolderName(WScript.ScriptFullName)
pyw = scriptDir & "\mouse_cycle.pyw"
ws.Run Chr(34) & "pythonw.exe" & Chr(34) & " " & Chr(34) & pyw & Chr(34), 0, False
