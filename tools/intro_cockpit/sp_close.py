# W is put in front by dash.sh. Closes the dash project, never another one
import substance_painter.project as p
f=(p.file_path() or "").replace("\\","/"); assert f==W+"dash.spp" and not p.needs_saving(), f
p.close(); print("closed", p.is_open())
