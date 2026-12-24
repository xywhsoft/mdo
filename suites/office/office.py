"""Private OOXML command for mdo. All object numbers are one-based."""
import argparse
import json
import os
from pathlib import Path
import runpy
import sys
import tempfile
import zipfile

EXAMPLES = {
    "docx": {"title":"Report", "paragraphs":["Overview",{"text":"Results","style":"Heading 1"}],
             "tables":[[["Name","Amount"],["North","42"]]]},
    "xlsx": {"sheets":[{"name":"Sales","rows":[["Name","Amount"],["North",42]],
                        "cells":{"B3":"=SUM(B2:B2)"},"header":True,"freeze":"A2","widths":{"A":18}}]},
    "pptx": {"slides":[{"title":"Results","bullets":["First","Second"]},
                       {"title":"Sales","chart":{"categories":["Q1","Q2"],"series":{"North":[10,20]}}}]},
}
FORMATS = {".docx":"word/document.xml", ".xlsx":"xl/workbook.xml", ".pptx":"ppt/presentation.xml"}


def require(ok, why):
    if not ok:
        raise ValueError(why)


def keys(mapping, allowed):
    require(isinstance(mapping,dict) and mapping, "Expected a non-empty JSON object")
    extra = mapping.keys() - set(allowed.split())
    require(not extra,"Unknown field(s) " + ", ".join(sorted(extra)))


def nth(items, index):
    index = int(index)
    require(1 <= index <= len(items), f"Index {index} outside 1..{len(items)}")
    return items[index-1]


def matrix(rows):
    require(isinstance(rows,list) and rows and all(isinstance(r,list) for r in rows)
            and len(rows[0]) and all(len(r)==len(rows[0]) for r in rows),"Expected a rectangular table")
    return rows


def check_parts(path):
    # Reject macros and malformed packages before opening them in a format library.
    from defusedxml.ElementTree import iterparse
    require(path.suffix.lower() in FORMATS, "Use .docx, .xlsx or .pptx")
    with zipfile.ZipFile(path) as z:
        parts = z.infolist()
        require(len(parts)<=10000 and sum(i.file_size for i in parts)<=256*1024**2,"Document exceeds read limits")
        names = set(z.namelist())
        require(len(names)==len(parts) and FORMATS[path.suffix.lower()] in names and
                "[Content_Types].xml" in names and "_rels/.rels" in names,"Incomplete or mismatched Office format")
        for part in parts:
            name = part.filename.lower()
            require(not (part.flag_bits & 1 or name.endswith("vbaproject.bin") or "/activex/" in name),
                    "Encrypted or active document content is unsupported")
            if name.endswith((".xml",".rels")):
                with z.open(part) as handle:
                    for _,node in iterparse(handle,forbid_dtd=True):
                        node.clear()
        require(z.testzip() is None,"Damaged archive")


def document(path, create=False):
    ext = path.suffix.lower()
    require(ext in FORMATS, "Use .docx, .xlsx or .pptx")
    if not create:
        check_parts(path)
    if ext==".docx":
        from docx import Document
        return Document(None if create else str(path))
    if ext==".pptx":
        from pptx import Presentation
        return Presentation(None if create else str(path))
    from openpyxl import Workbook, load_workbook
    return Workbook() if create else load_workbook(path,rich_text=True)


def change_word(doc, spec, create):
    from docx.shared import Inches
    keys(spec,"title paragraphs tables pictures set_paragraphs set_cells")
    for index,text in spec.get("set_paragraphs",{}).items():
        nth(doc.paragraphs,index).text = str(text)
    for table,row,col,text in spec.get("set_cells",[]):
        target = nth(doc.tables,table)
        nth(nth(target.rows,row).cells,col).text = str(text)
    if "title" in spec:
        doc.add_heading(spec["title"],0)
    for item in spec.get("paragraphs",[]):
        if isinstance(item,str):
            doc.add_paragraph(item)
        else:
            keys(item,"text style")
            doc.add_paragraph(item["text"],item.get("style"))
    for rows in spec.get("tables",[]):
        matrix(rows)
        table = doc.add_table(rows=len(rows),cols=len(rows[0]))
        table.style = "Table Grid"
        for row,items in zip(table.rows,rows):
            for cell,value in zip(row.cells,items):
                cell.text = str(value)
    for image in spec.get("pictures",[]):
        doc.add_picture(image,width=Inches(5.5))


def change_excel(book, spec, create):
    from openpyxl.styles import Font, PatternFill
    from openpyxl.utils import column_index_from_string, get_column_letter
    keys(spec,"sheets")
    sheets = spec["sheets"]
    require(isinstance(sheets,list) and sheets,"Specify at least one sheet")
    if create:
        book.remove(book.active)
    names = set()
    def write(cell,value):
        if isinstance(value,dict):
            keys(value,"literal")
            value = value["literal"]
            require(isinstance(value,str) and len(value)<=32767,"Expected text within Excel cell limit")
            cell.value = value
            cell.data_type = "s"
        else:
            require(not isinstance(value,str) or len(value)<=32767,"Excel text exceeds 32767 characters")
            cell.value = value
        require(cell.column<=16384,"Cell outside Excel column range")
    for change in sheets:
        keys(change,"name rows cells header freeze widths formats new")
        name = change["name"]
        require(isinstance(name,str) and 0<len(name)<=31 and name.casefold() not in names,"Invalid or duplicate sheet")
        names.add(name.casefold())
        if create or change.get("new"):
            require(name.casefold() not in {n.casefold() for n in book.sheetnames},"Sheet already exists")
            sheet = book.create_sheet(name)
        else:
            sheet = book[name]
        first = sheet.max_row+1 if sheet._cells else 1
        for start,row in enumerate(change.get("rows",[]),first):
            require(isinstance(row,list) and row,"Expected a row of cells")
            for column,item in enumerate(row,1):
                write(sheet.cell(start,column),item)
        for address,value in change.get("cells",{}).items():
            write(sheet[address],value)
        if "freeze" in change:
            sheet.freeze_panes = change["freeze"]
        for column,width in change.get("widths",{}).items():
            require(column_index_from_string(column)<=16384 and 0<width<=255,"Invalid column width")
            sheet.column_dimensions[column].width = width
        for address,fmt in change.get("formats",{}).items():
            sheet[address].number_format = fmt
        if change.get("header"):
            for cell in sheet[1]:
                cell.font = Font(color="FFFFFF",bold=True)
                cell.fill = PatternFill("solid",fgColor="24496C")
            sheet.auto_filter.ref = "A1:"+get_column_letter(sheet.max_column)+str(sheet.max_row)


def change_ppt(deck, spec, create):
    from pptx.util import Inches, Pt
    from pptx.chart.data import CategoryChartData
    from pptx.enum.chart import XL_CHART_TYPE
    keys(spec,"slides set_titles set_text")
    for number,title in spec.get("set_titles",{}).items():
        shape = nth(deck.slides,number).shapes.title
        require(shape is not None,"Target slide has no title placeholder")
        shape.text = title
    for slide,index,content in spec.get("set_text",[]):
        shape = nth(nth(deck.slides,slide).shapes,index)
        require(shape.has_text_frame,"Target shape has no text frame")
        shape.text = content
    for item in spec.get("slides",[]):
        keys(item,"title bullets text chart picture table notes")
        kinds = [k for k in ("bullets","text","chart","picture","table") if k in item]
        require(len(kinds)<=1,"Choose one body type per slide")
        layout = next((l for l in deck.slide_layouts if l.name=="Title Only"),deck.slide_layouts[0])
        s = deck.slides.add_slide(layout)
        title = s.shapes.title
        if title is None:
            title = s.shapes.add_textbox(Inches(.5),Inches(.15),deck.slide_width-Inches(1),Inches(1))
        title.text = item["title"]
        if "notes" in item:
            s.notes_slide.notes_text_frame.text = item["notes"]
        x,y = Inches(.6), Inches(1.6)
        width,height = deck.slide_width-2*x,deck.slide_height-y-Inches(.5)
        if "chart" in item:
            chart = item["chart"]
            keys(chart,"categories series")
            data = CategoryChartData()
            data.categories = chart["categories"]
            for label,values in chart["series"].items():
                require(len(values)==len(chart["categories"]),"Chart category count mismatch")
                data.add_series(label,values)
            shape = s.shapes.add_chart(XL_CHART_TYPE.COLUMN_CLUSTERED,x,y,width,height,data)
            shape.chart.has_legend = True
        elif "picture" in item:
            pic = s.shapes.add_picture(item["picture"],x,y,width=width)
            if pic.height>height:
                pic.width = int(pic.width*height/pic.height)
                pic.height = height
            pic.left = (deck.slide_width-pic.width)//2
        elif "table" in item:
            rows = matrix(item["table"])
            table = s.shapes.add_table(len(rows),len(rows[0]),x,y,width,height).table
            for i,row in enumerate(rows):
                for j,v in enumerate(row):
                    table.cell(i,j).text = str(v)
        elif kinds:
            box = s.shapes.add_textbox(x,y,width,height).text_frame
            box.word_wrap = True
            box.text = item["text"] if "text" in item else "\n".join("• "+v for v in item["bullets"])
            for p in box.paragraphs:
                p.font.size = Pt(22)
                p.space_after = Pt(12)
    require(len(deck.slides),"Presentation needs at least one slide")


def describe(doc, ext, full):
    if ext==".docx":
        result = dict(paragraph_count=len(doc.paragraphs),table_count=len(doc.tables),pictures=len(doc.inline_shapes))
        if full:
            result.update(paragraphs=[p.text for p in doc.paragraphs],
                          tables=[[[c.text for c in row.cells] for row in t.rows] for t in doc.tables])
        return result
    if ext==".xlsx":
        sheets = []
        for sheet in doc.worksheets:
            info = dict(name=sheet.title,dimensions=sheet.calculate_dimension())
            if full:
                # Iterate populated cells, not a potentially enormous sparse rectangle.
                info["cells"] = {c.coordinate:c.value for c in sheet._cells.values() if c.value is not None}
                info["formulas"] = [c.coordinate for c in sheet._cells.values() if c.data_type=="f"]
            sheets.append(info)
        return dict(sheets=sheets)
    slides = []
    for slide in doc.slides:
        info = dict(title=slide.shapes.title.text if slide.shapes.title is not None else "",shape_count=len(slide.shapes))
        if full:
            bodies = []
            for i,shape in enumerate(slide.shapes,1):
                part = dict(index=i,name=shape.name)
                if shape.has_text_frame:
                    part["text"] = shape.text
                if shape.has_table:
                    part["table"] = [[cell.text for cell in row.cells] for row in shape.table.rows]
                if shape.has_chart:
                    part["series"] = {s.name:list(s.values) for s in shape.chart.series}
                bodies.append(part)
            info["shapes"] = bodies
            if slide.has_notes_slide:
                info["notes"] = slide.notes_slide.notes_text_frame.text
        slides.append(info)
    return dict(slides=slides)


def modify(args):
    create = args.action=="create"
    src = args.file
    dest = src if create else args.output
    require(dest is not None,"edit needs --output NEW_FILE")
    ext = src.suffix.lower()
    require(dest.suffix.lower()==ext,"Output must use the original format")
    require(create or dest.resolve()!=src.resolve(),"Preserve the original. Specify a new output path")
    require(not dest.exists(),"Output already exists")
    spec = json.load(sys.stdin) if str(args.spec)=="-" else json.loads(args.spec.read_text(encoding="utf-8-sig"))
    doc = document(src,create)
    {".docx":change_word,".xlsx":change_excel,".pptx":change_ppt}[ext](doc,spec,create)
    fd, name = tempfile.mkstemp(suffix=ext,dir=dest.parent)
    os.close(fd)
    temporary = Path(name)
    try:
        doc.save(temporary)
        summary = describe(document(temporary),ext,False)
        # Publish the verified sibling exclusively. No replace, even if the
        # destination appeared during a long save.
        if os.name=="nt":
            temporary.rename(dest)
        else:
            os.link(temporary,dest)
    finally:
        temporary.unlink(missing_ok=True)
    return dict(file=str(dest.resolve()),verified=True,**summary)


def emit(result, output=None):
    raw = json.dumps(result,ensure_ascii=False,default=str,allow_nan=False)
    if output:
        with output.open("x",encoding="utf-8") as f:
            f.write(raw)
    elif len(raw.encode())>12000:
        with tempfile.NamedTemporaryFile(mode="w",encoding="utf-8",prefix="office-result-",suffix=".json",
                                         dir=Path.cwd(),delete=False) as f:
            f.write(raw)
            output = Path(f.name)
    if output:
        raw = json.dumps(dict(preview=raw[:1000],path=str(output.resolve()),bytes=output.stat().st_size,
                              hint="Read the full JSON from path with the read tool."),ensure_ascii=False)
    print(raw)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action",required=True)
    sub.add_parser("help")
    py = sub.add_parser("python",help="Run an explicitly supplied Python script with the private libraries")
    py.add_argument("file",type=Path)
    py.add_argument("arguments",nargs=argparse.REMAINDER)
    for command in ("inspect","extract","validate","create","edit"):
        p = sub.add_parser(command)
        p.add_argument("file",type=Path)
        if command in ("create","edit"):
            p.add_argument("--spec",type=Path,required=True,help="UTF-8 JSON filename or - for stdin")
        if command!="create":
            p.add_argument("--output",type=Path,required=command=="edit")
    args = parser.parse_args()
    if args.action=="help":
        emit(dict(create=EXAMPLES,edit=dict(docx={"set_paragraphs":{"1":"Title"},"set_cells":[[1,1,1,"Item"]]},
                                            xlsx={"sheets":[{"name":"Sales","cells":{"B2":22}}]},
                                            pptx={"set_titles":{"1":"New title"}}),
                  usage=["office create NEW --spec spec.json","office edit SOURCE --spec changes.json --output NEW",
                         "office inspect|extract|validate SOURCE [--output result.json]","office python SCRIPT.py [args...]"]))
    elif args.action=="python":
        require(args.file.is_file() and args.file.suffix.lower()==".py","Specify a Python file")
        sys.argv = [str(args.file.resolve()),*args.arguments]
        runpy.run_path(sys.argv[0],run_name="__main__")
    elif args.action in ("create","edit"):
        emit(modify(args))
    else:
        doc = document(args.file)
        emit(dict(file=str(args.file.resolve()),verified=True,**describe(doc,args.file.suffix.lower(),args.action=="extract")),
             args.output)


if __name__=="__main__":
    try:
        main()
    except Exception as exc:
        print(json.dumps(dict(error=type(exc).__name__,message=str(exc)),ensure_ascii=False),file=sys.stderr)
        sys.exit(1)
