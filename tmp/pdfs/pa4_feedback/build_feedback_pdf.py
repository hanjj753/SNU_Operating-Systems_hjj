from pathlib import Path
import json
from xml.sax.saxutils import escape

from reportlab.lib.enums import TA_CENTER, TA_RIGHT, TA_JUSTIFY
from reportlab.lib.pagesizes import A4
from reportlab.lib.styles import ParagraphStyle
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import SimpleDocTemplate, Paragraph, PageBreak, Preformatted

ROOT = Path(__file__).resolve().parents[3]
WORK = Path(__file__).resolve().parent
OUT = ROOT / 'output/pdf/Design Document_PA4_2024-10189_한재준_피드백반영.pdf'
source = json.loads((WORK / 'source_paragraphs.json').read_text(encoding='utf-8'))
original = {p['index']: p['text'] for p in source}
pdfmetrics.registerFont(TTFont('Body', 'C:/Windows/Fonts/HANDotum.ttf'))
pdfmetrics.registerFont(TTFont('BodyBold', 'C:/Windows/Fonts/HANDotumB.ttf'))
pdfmetrics.registerFont(TTFont('Code', 'C:/Windows/Fonts/consola.ttf'))
pdfmetrics.registerFontFamily('Body', normal='Body', bold='BodyBold')
styles = {
    'title': ParagraphStyle('title', fontName='BodyBold', fontSize=14, leading=21,
                           alignment=TA_CENTER, spaceAfter=19),
    'identity': ParagraphStyle('identity', fontName='Body', fontSize=10.5, leading=17,
                              alignment=TA_RIGHT, spaceAfter=20),
    'h1': ParagraphStyle('h1', fontName='BodyBold', fontSize=11, leading=17,
                        spaceBefore=8, spaceAfter=4, keepWithNext=True),
    'h2': ParagraphStyle('h2', fontName='BodyBold', fontSize=10.2, leading=16,
                        spaceBefore=8, spaceAfter=4, keepWithNext=True),
    'sub': ParagraphStyle('sub', fontName='BodyBold', fontSize=9.9, leading=15,
                         spaceBefore=6, spaceAfter=4, keepWithNext=True),
    'body': ParagraphStyle('body', fontName='Body', fontSize=9.9, leading=15,
                          alignment=TA_JUSTIFY, wordWrap='CJK', spaceAfter=6,
                          firstLineIndent=9),
    'item': ParagraphStyle('item', fontName='Body', fontSize=9.9, leading=15,
                          wordWrap='CJK', spaceAfter=5),
    'field': ParagraphStyle('field', fontName='Body', fontSize=9.9, leading=15,
                           wordWrap='CJK', leftIndent=9, spaceAfter=4),
    'code': ParagraphStyle('code', fontName='Code', fontSize=8, leading=10.5,
                          leftIndent=9, spaceBefore=3, spaceAfter=7),
}
story = []
content_audit = []

def p(text, style='body'):
    story.append(Paragraph(escape(text.strip()), styles[style]))
    content_audit.append(text.strip())

def emit(n):
    text = original[n]
    if n in (3, 20, 130):
        p(text, 'h1')
    elif n in (4, 10, 17, 21, 47, 50, 93, 117, 120, 127, 131, 133, 136, 139):
        p(text.replace('\u2013', '-'), 'h2')
    elif text and text[0] in '①②③④⑤⑥':
        p(text, 'item')
    else:
        p(text)

def emit_range(first, last):
    for n in range(first, last + 1):
        emit(n)

def field(text):
    p('- ' + text, 'field')

def code(first, last, replacement=None):
    text = replacement or '\n'.join(original[n] for n in range(first, last+1))
    story.append(Preformatted(text, styles['code']))
    content_audit.append(text)

def page():
    story.append(PageBreak())

# The source PDF and its HWP have been checked for identical body text.
# Preserve all unreviewed paragraphs, including the user's own revisions.
p(original[0], 'title')
p(original[1] + '<br/>' + original[2], 'identity')
# Replace the escaped line-break markup with an actual Paragraph break.
story[-1] = Paragraph(escape(original[1]) + '<br/>' + escape(original[2]), styles['identity'])
emit_range(3, 10)
p('① mmap_region', 'sub')
p('mmap_region은 각 process가 예약한 가상 주소 영역의 정보를 저장한다. proc의 regions[4]에 두어 process별 최대 네 영역을 관리하며, 각 필드는 다음과 같은 이유로 필요하다.')
field('valid: 배열의 해당 자리가 실제로 사용 중인지를 나타냄. mmap()에서 빈 자리를 찾고, fault 처리와 munmap()에서 유효한 영역만 검사하기 위해 필요함.')
field('addr: 예약한 영역의 시작 가상 주소를 저장함. 영역 중첩 검사, fault 주소의 소속 판단, munmap()의 시작 주소 확인 및 공유 표의 offset 계산에 사용함.')
field('length: page 크기에 맞게 올림한 영역의 길이를 저장함. addr + length로 영역의 끝을 구하며, fault를 허용할 범위와 해제할 page의 범위를 결정함.')
field('prot: PROT_READ 또는 PROT_WRITE를 저장함. 최초 매핑의 R/W 권한을 정하고, 원래 읽기 전용인 영역의 store를 COW로 잘못 허용하지 않기 위해 필요함.')
field('flags: PRIVATE/SHARED 여부와 HUGEPAGE 여부를 저장함. fork() 시 공유 또는 COW를 선택하고, 할당·매핑·복사·해제의 단위를 4 KB 또는 2 MiB로 결정함.')
field('obj: 이 영역에 대응하는 mmap_object를 가리키는 포인터임. fork()로 상속한 영역들이 같은 object를 참조하도록 하여 공통의 공유 상태와 수명을 관리함.')

page()
p('② mmap_object', 'sub')
p('mmap_region은 process별 주소와 권한을 설명하지만, fork()로 상속된 여러 영역이 함께 유지해야 할 상태는 따로 필요하다. 이를 위해 mmap_object를 두었으며, 특히 부모가 접근하지 않은 SHARED 영역에서도 자식이 먼저 만든 frame을 나중에 부모가 찾을 수 있도록 하였다.')
field('refs: 이 object를 가리키는 유효한 mmap_region의 수를 저장함. fork()에서 증가시키고 munmap(), exit(), 성공한 exec()에서 감소시키며, 0이 되었을 때 object의 자원을 정리함. 물리 frame의 참조 수와는 별개임.')
field('lock: object의 공유 frame 표를 보호하는 spinlock임. 여러 process가 같은 offset에서 동시에 최초 fault를 내더라도 frame 조회와 생성이 하나의 임계 구역에서 이루어져 중복 할당을 막음. refs의 변경은 별도의 mmap_state.lock으로 보호함.')
field('pages: 영역 시작점으로부터의 offset을 물리 frame에 대응시키는 내부 page table의 root임. MAP_SHARED에서만 사용하며 첫 fault 때 생성하므로, 접근하지 않은 영역에는 이 표도 할당하지 않음. 사용자 page table과 별개이므로 PTE_U를 설정하지 않음.')
field('length: 올림한 영역의 전체 길이를 저장함. 공유 표를 조회할 때 offset의 범위를 검사하고, 마지막 영역이 사라졌을 때 uvmfree()로 공유 표와 frame을 정리할 범위를 결정함.')
p('공유 표에 등록한 frame은 object가 참조를 하나 보유하고, 각 process의 PTE도 별도의 참조를 가진다. 따라서 자식이 먼저 쓰고 종료하더라도 부모의 영역이 남아 있으면 공유 내용이 유지된다. MAP_PRIVATE에서도 object의 refs로 상속 관계와 전역 영역의 수명을 관리하지만, pages를 공통의 데이터 frame 표로 사용하지는 않는다.')
emit(17)
p('mmap_state는 system 전체의 mmap object를 관리하는 전역 구조체이다. proc의 regions[4]만으로는 process별 제한만 확인할 수 있으므로, 전역 최대 64개의 서로 다른 영역과 fork()로 상속된 object의 수명을 함께 관리하기 위해 추가하였다.')
field('objects[64]: system 전체에서 사용할 수 있는 mmap_object의 자리임. 새 mmap()은 refs가 0인 object를 찾아 사용하고, 빈 자리가 없으면 실패하므로 전역 64개 제한을 지킬 수 있음.')
field('count: 현재 사용 중인 서로 다른 mmap_object의 수를 저장함. 새 mmap()이 성공하면 증가하고 마지막 영역의 참조가 사라지면 감소함. fork()는 기존 object를 상속하므로 이 값은 증가시키지 않음.')
field('lock: object 자리의 할당과 반환, count 및 각 object의 refs 변경을 보호함. 최종 정리가 끝날 때까지 유지하여 다른 CPU가 정리 중인 object를 새 mmap()에 재사용하지 못하게 함.')
p('한편 riscv.h에서는 PTE의 software 전용 bit 8을 PTE_COW로 정의하였다. 원래부터 읽기 전용인 page와 COW 때문에 일시적으로 쓰기가 금지된 page를 구분하여, 후자의 store에 대해서만 쓰기 가능한 frame으로 전환하기 위해 필요하다.')

page()
emit_range(20, 22)
code(24, 44)
emit(45)
p('kinit()에서는 우선 모든 frame을 사용 중으로 표시하고, freerange(end, PHYSTOP)에서 kernel 이후의 frame만 반환한다. 따라서 kernel이 차지한 공간을 잘못 할당하지 않으며, 초기 카운터에서도 kernel 공간은 used4k에 포함된다.')
p('kalloc()과 kalloc_huge()는 할당한 frame의 각 byte를 5(0x05)로 채우고, 마지막 참조가 해제될 때에는 1(0x01)로 채운다. 이는 초기화되지 않은 메모리 사용이나 해제 후 접근의 흔적을 확인하기 위한 디버깅 패턴이며, frame의 내용이 0임을 보장하는 초기화는 아니다. anonymous mmap에서는 최초 접근 시 값이 0이어야 하므로, vmfault() 또는 공유 fault 처리 함수에서 새로 얻은 frame 전체에 memset(mem, 0, size)를 수행한 뒤 매핑한다.')
emit_range(47, 49)

page()
emit_range(50, 52)
code(54, 78)
emit(79)
code(81, 91)
emit(92)

page()
emit_range(93, 94)
code(96, 111, '''mmapfork(parent, child):
  for each valid region r in parent:
    copy r to child; hold(r.obj)
    for each page-sized position in r:
      if parent has no physical mapping: continue
      pa, perm = parent's frame and PTE flags
      if r is MAP_PRIVATE and PROT_WRITE:
        perm = (perm without W) with COW
      add frame reference
      map the same frame in child using r's page size
      if mapping fails:
        drop the just-added frame reference
        clean up all child's mmap regions; return -1
  for each mapped page in parent's writable private regions:
    clear W; set COW
  flush TLB; return 0''')
emit_range(112, 119)

page()
emit_range(120, 135)

emit(136)
p('2-6절에서 고려한 여섯 corner case는 다음과 같은 방법으로 검증하였다. page 크기에 따라 결과가 달라질 수 있는 동작은 일반 page와 huge page에서 모두 확인하였으며, 실행 후에는 shell의 메모리 카운터가 기준값으로 돌아오는지도 함께 확인하였다.')
p('① 잘못된 입력: 잘못된 length, prot, flags 및 정렬 조건으로 mmap()을 호출하여 0을 반환하는지 확인하였다. 길이 100의 huge 영역을 예약한 뒤 그 안의 다른 주소에 겹쳐 매핑해도 거부되었고, 영역 내부 주소를 전달한 munmap()은 -1을 반환하였다.', 'item')
p('② 최초 접근 전 fork(): 부모가 영역을 사용하기 전에 fork()하고 자식이 먼저 값을 쓰도록 하였다. SHARED에서는 자식 종료 후 부모가 처음 읽어도 그 값이 유지되었고, PRIVATE에서는 부모의 최초 읽기 값이 0으로 남아 각자 별도의 frame을 사용하는 것을 확인하였다.', 'item')
p('③ 권한 위반과 자원 부족: 자식이 PROT_READ 영역에 store하면 해당 자식만 종료되고 부모는 계속 실행되었다. frame 고갈 상태의 최초 접근과 COW, fork() 중간 실패도 확인하여 kernel panic 없이 실패를 처리하고, 부모의 값과 메모리 카운터가 유지되는지 검사하였다.', 'item')
p('④ 마지막 참조와 미할당 영역 해제: 미접근 영역의 munmap(), 공유 중인 자식의 종료 및 마지막 영역의 해제 전후를 비교하였다. 성공한 exec()는 자원을 정리하고 실패한 exec()는 기존 값을 유지하였다. 자식 종료 후 단독 소유자가 COW page에 쓸 때에는 frame 수가 증가하지 않았다.', 'item')
p('⑤ page 크기를 바꾸어 같은 주소 재사용: 일반 page를 사용하고 munmap()한 뒤 같은 주소를 huge page로 다시 매핑하였다. 반대 순서도 실행하였으며, PRIVATE와 SHARED 모두 새 값을 정상적으로 읽고 써서 빈 L0 table로 인한 매핑 실패가 없음을 확인하였다.', 'item')
p('⑥ 다중 CPU: 4 CPU 환경에서 여덟 자식을 함께 실행하여 같은 SHARED page에 최초 접근하게 하였다. 각 자식의 기록과 누적값 8이 유지되고 huge frame은 하나만 생성되었다. PRIVATE COW에서는 자식들의 쓰기가 부모의 내용을 바꾸지 않는지 확인하였다.', 'item')
emit_range(139, 140)

def footer(canvas, doc):
    canvas.saveState()
    canvas.setFont('Body', 8)
    canvas.drawCentredString(A4[0] / 2, 42, str(doc.page))
    canvas.restoreState()

doc = SimpleDocTemplate(str(OUT), pagesize=A4, leftMargin=71, rightMargin=71,
                        topMargin=70, bottomMargin=62,
                        title='Design Document - PA4', author='한재준 (2024-10189)')
doc.build(story, onFirstPage=footer, onLaterPages=footer)
(WORK / 'revised_content.txt').write_text('\n\n'.join(content_audit), encoding='utf-8')
print(OUT)
