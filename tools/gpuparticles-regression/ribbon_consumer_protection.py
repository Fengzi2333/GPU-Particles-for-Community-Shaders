"""Worker-owned byte identity check; parent frozen manifests and binaries are read only."""
import ribbon_consumer_gpu as h
import json,hashlib
manifest=json.loads((h.EVIDENCE/'protected-bytecode-baseline.json').read_text(encoding='utf-8'))
results=[]
for variant in manifest['variants']:
    binary=h.g.compile_shader('consumer-'+variant['label'],h.cases.PREFIX+variant['file'],variant['profile'],variant['defines'])
    frozen=h.EVIDENCE/'runtime-baseline-bytecode'/(variant['label']+'.bin')
    digest=hashlib.sha256(binary.read_bytes()).hexdigest()
    assert frozen.read_bytes()==binary.read_bytes(),variant['label']+' protected DXBC changed'
    assert digest==variant['sha256']
    results.append(dict(variant,sha256=digest))
(h.OUT/'protected-bytecode.json').write_text(json.dumps({'status':'PASS','variants':results},indent=2)+'\n',encoding='utf-8')
print('PASS',len(results),'frozen old shader bytecode identities')
