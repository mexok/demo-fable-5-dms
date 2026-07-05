#!/bin/bash
# End-to-end smoke test of the DMS API
set -u
B=http://localhost:8090
PASS=0; FAIL=0
ck() { # ck <desc> <expected-substr> <actual>
  if [[ "$3" == *"$2"* ]]; then PASS=$((PASS+1)); echo "ok: $1";
  else FAIL=$((FAIL+1)); echo "FAIL: $1"; echo "  expected substr: $2"; echo "  got: $3"; fi
}
J() { python3 -c "import sys,json;d=json.load(sys.stdin);print(d$1)"; }

# --- login as admin ---
R=$(curl -s $B/api/login -d '{"username":"admin","password":"admin"}')
ck "admin login" '"token"' "$R"
T=$(echo "$R" | J "['token']")
A="Authorization: Bearer $T"

# --- wrong password rejected ---
R=$(curl -s $B/api/login -d '{"username":"admin","password":"wrong"}')
ck "bad login rejected" 'invalid' "$R"

# --- unauthenticated rejected ---
R=$(curl -s $B/api/documents)
ck "auth required" 'authentication required' "$R"

# --- groups ---
R=$(curl -s -H "$A" $B/api/groups -d '{"name":"accounting"}'); ck "create group accounting" '"id"' "$R"
GID1=$(echo "$R" | J "['id']")
R=$(curl -s -H "$A" $B/api/groups -d '{"name":"management"}'); GID2=$(echo "$R" | J "['id']")
ck "create group management" '"id"' "$R"
R=$(curl -s -H "$A" $B/api/groups -d '{"name":"accounting"}')
ck "duplicate group rejected" 'already exists' "$R"

# --- users ---
R=$(curl -s -H "$A" $B/api/users -d "{\"username\":\"alice\",\"password\":\"pw1\",\"is_editor\":true,\"group_ids\":[$GID1]}")
ck "create editor alice (accounting)" '"alice"' "$R"
UA=$(echo "$R" | J "['id']")
R=$(curl -s -H "$A" $B/api/users -d "{\"username\":\"bob\",\"password\":\"pw2\",\"group_ids\":[$GID2]}")
ck "create user bob (management)" '"bob"' "$R"
UB=$(echo "$R" | J "['id']")
R=$(curl -s -H "$A" $B/api/users -d "{\"username\":\"carol\",\"password\":\"pw3\"}")
UC=$(echo "$R" | J "['id']")
ck "create user carol (no groups)" '"carol"' "$R"

# login the others
TA=$(curl -s $B/api/login -d '{"username":"alice","password":"pw1"}' | J "['token']")
TB=$(curl -s $B/api/login -d '{"username":"bob","password":"pw2"}' | J "['token']")
TC=$(curl -s $B/api/login -d '{"username":"carol","password":"pw3"}' | J "['token']")
AA="Authorization: Bearer $TA"; AB="Authorization: Bearer $TB"; AC="Authorization: Bearer $TC"

# --- non-admin cannot create users ---
R=$(curl -s -H "$AB" $B/api/users -d '{"username":"x","password":"y"}')
ck "non-admin cannot create users" 'administrator role required' "$R"

# --- classes: base class by editor alice ---
BODY=$(python3 - "$GID1" "$UB" <<'EOF'
import json,sys
gid,ub=int(sys.argv[1]),int(sys.argv[2])
print(json.dumps({"name":"BaseDoc","description":"base class",
 "attrs":[{"name":"Author","type":"text","required":True},{"name":"Date","type":"date","required":False}],
 "perms":[{"group_id":gid},{"user_id":ub}]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/classes -d "$BODY")
ck "editor creates class BaseDoc" '"id"' "$R"
CID=$(echo "$R" | J "['id']")

# --- non-editor cannot create classes ---
R=$(curl -s -H "$AB" $B/api/classes -d '{"name":"Nope"}')
ck "non-editor cannot create classes" 'editor role required' "$R"

# --- child class inherits ---
R=$(curl -s -H "$AA" $B/api/classes -d "{\"name\":\"Invoice\",\"parent_id\":$CID,\"attrs\":[{\"name\":\"Amount\",\"type\":\"float\",\"required\":true}],\"perms\":[{\"group_id\":$GID1},{\"group_id\":$GID2}]}")
ck "create child class Invoice" '"id"' "$R"
CID2=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/classes/$CID2)
ck "child sees inherited attr Author" '"Author"' "$R"
AID_AUTHOR=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print([a['id'] for a in d['attrs'] if a['name']=='Author'][0])")
AID_AMOUNT=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print([a['id'] for a in d['attrs'] if a['name']=='Amount'][0])")

# --- inheritance cycle rejected ---
R=$(curl -s -X PUT -H "$AA" $B/api/classes/$CID -d "{\"name\":\"BaseDoc\",\"parent_id\":$CID2}")
ck "inheritance cycle rejected" 'cycle' "$R"

# --- workflows are standalone entities ---
WF='workflow "Approval"
-- bound to the base class, applies to subclasses too
class "BaseDoc"
step "Review" {
  group = "accounting"
  description = "Check the numbers"
}
step "Approve" {
  group = "management"
}'
BODY=$(python3 - "$WF" <<'EOF'
import json,sys
print(json.dumps({"name":"Approval","script":sys.argv[1]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/workflows -d "$BODY")
ck "editor creates workflow Approval" '"id"' "$R"
WFID=$(echo "$R" | J "['id']")

R=$(curl -s -H "$AA" $B/api/workflows -d '{"name":"Broken","script":"step \"X\" { }"}')
ck "invalid workflow script rejected" "missing required property 'group'" "$R"
R=$(curl -s -H "$AA" $B/api/workflows -d '{"name":"BadClass","script":"class \"NoSuch\"\nstep \"X\" { group = \"g\" }"}')
ck "unknown class binding rejected" 'does not exist' "$R"
R=$(curl -s -H "$AB" $B/api/workflows -d '{"name":"Nope","script":"step \"X\" { group = \"g\" }"}')
ck "non-editor cannot create workflows" 'editor role required' "$R"
R=$(curl -s -H "$AA" $B/api/workflows)
ck "workflow list shows Approval" '"Approval"' "$R"
R=$(curl -s -H "$AA" $B/api/classes/$CID2)
ck "workflow on parent class applies to child" '"Approval"' "$R"

# --- DSL documentation downloadable ---
R=$(curl -s -H "$AA" $B/api/workflow-dsl.md)
ck "DSL documentation downloadable" '# DMS Workflow DSL' "$R"
R=$(curl -s $B/api/workflow-dsl.md)
ck "DSL documentation requires auth" 'authentication required' "$R"

# --- carol (no perms) sees no classes / cannot create doc ---
R=$(curl -s -H "$AC" $B/api/classes)
ck "carol sees empty class list" '[]' "$R"
R=$(curl -s -H "$AC" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"x\"}")
ck "carol cannot create doc" 'no access' "$R"

# --- bob subscribes to Invoice notifications ---
R=$(curl -s -H "$AB" $B/api/subscriptions -d "{\"class_id\":$CID2,\"on\":true}")
ck "bob subscribes to Invoice" '"subscribed":true' "$R"

# --- alice creates document with file (required attr enforced) ---
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"INV-001\",\"attrs\":{\"$AID_AUTHOR\":\"alice\"}}")
ck "missing required attr rejected" 'Amount' "$R"; ck "missing required attr rejected (msg)" 'is missing' "$R"
DATA=$(printf 'hello version one' | base64)
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"INV-001\",\"attrs\":{\"$AID_AUTHOR\":\"alice\",\"$AID_AMOUNT\":\"250\"},\"file\":{\"filename\":\"invoice.txt\",\"data\":\"$DATA\"}}")
ck "alice creates doc with v1 file" '"id"' "$R"
DID=$(echo "$R" | J "['id']")

# --- bob got a notification ---
R=$(curl -s -H "$AB" $B/api/notifications)
ck "bob notified about new document" 'INV-001' "$R"

# --- versioning: upload v2, attrs unchanged ---
DATA2=$(printf 'hello version two, longer content' | base64)
R=$(curl -s -H "$AB" $B/api/documents/$DID/versions -d "{\"filename\":\"invoice_v2.txt\",\"data\":\"$DATA2\"}")
ck "bob uploads version 2" '"version":2' "$R"
R=$(curl -s -H "$AA" $B/api/documents/$DID)
ck "attrs survived version upload" '"value":"250"' "$R"
ck "two versions listed" '"version":2' "$R"

# --- download v1 ---
R=$(curl -s -H "$AA" $B/api/documents/$DID/versions/1/download)
ck "download v1 content" 'hello version one' "$R"
R=$(curl -s -H "$AC" $B/api/documents/$DID/versions/1/download)
ck "carol cannot download" 'no access' "$R"

# --- workflow execution ---
R=$(curl -s -H "$AA" $B/api/documents/$DID)
ck "doc lists applicable workflow" '"Approval"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/documents/$DID/workflows/$WFID/start)
ck "alice starts Approval workflow" '"instance_id"' "$R"
IID=$(echo "$R" | J "['instance_id']")

# bob (management) may NOT complete step 1 (accounting)
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID/complete)
ck "wrong group blocked on step 1" 'member of group' "$R"; ck "step 1 names group accounting" 'accounting' "$R"
# alice (accounting) completes step 1
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID/complete)
ck "alice completes Review" '"remaining":1' "$R"
# alice may NOT complete step 2 (management)
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID/complete)
ck "alice blocked on step 2" 'member of group' "$R"; ck "step 2 names group management" 'management' "$R"
# bob completes step 2 -> workflow completed
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID/complete)
ck "bob completes Approve" '"remaining":0' "$R"
R=$(curl -s -H "$AA" $B/api/documents/$DID)
ck "instance marked completed" '"status":"completed"' "$R"
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID/complete)
ck "completed instance locked" 'not active' "$R"

# --- link steps: workflow requiring action on different files ---
WF2='class "Invoice"
step "Attach delivery note" {
  group = "accounting"
  link  = "required"
}'
BODY=$(python3 - "$WF2" <<'EOF'
import json,sys
print(json.dumps({"name":"Delivery","script":sys.argv[1]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/workflows -d "$BODY")
ck "create link-step workflow" '"id"' "$R"
WFID2=$(echo "$R" | J "['id']")
R=$(curl -s -X POST -H "$AA" $B/api/documents/$DID/workflows/$WFID2/start)
IID2=$(echo "$R" | J "['instance_id']")
ck "start link-step workflow" '"instance_id"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID2/complete)
ck "link step requires a link" 'requires linking' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID2/complete -d "{\"link_document_id\":$DID}")
ck "self-link rejected" 'itself' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"DELIVERY-001\",\"attrs\":{\"$AID_AUTHOR\":\"alice\",\"$AID_AMOUNT\":\"0\"}}")
DID2=$(echo "$R" | J "['id']")
ck "create additional document to link" '"id"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID2/complete -d "{\"link_document_id\":$DID2}")
ck "complete step with linked document" '"remaining":0' "$R"
R=$(curl -s -H "$AA" $B/api/documents/$DID)
ck "document shows link" 'DELIVERY-001' "$R"
ck "step records linked document" "\"linked_document_id\":$DID2" "$R"
R=$(curl -s -H "$AA" $B/api/documents/$DID2)
ck "linked document shows reverse link" 'INV-001' "$R"

# --- autostart on upload ---
WF3='workflow "Auto Review"
class "Invoice"
autostart "upload"
step "Check" { group = "accounting" }'
BODY=$(python3 - "$WF3" <<'EOF'
import json,sys
print(json.dumps({"name":"AutoReview","script":sys.argv[1]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/workflows -d "$BODY")
ck "create autostart-upload workflow" '"id"' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"INV-002\",\"attrs\":{\"$AID_AUTHOR\":\"alice\",\"$AID_AMOUNT\":\"99\"}}")
DID3=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/documents/$DID3)
ck "workflow auto-started on document creation" '"AutoReview"' "$R"
N=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print(len(d['instances']))")
[ "$N" = "1" ] && { PASS=$((PASS+1)); echo "ok: exactly one auto instance"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 1 instance, got $N"; }
# a new version while the instance is active does not start a second one
R=$(curl -s -H "$AA" $B/api/documents/$DID3/versions -d "{\"filename\":\"a.txt\",\"data\":\"$DATA\"}")
N=$(curl -s -H "$AA" $B/api/documents/$DID3 | python3 -c "import json,sys;d=json.load(sys.stdin);print(len(d['instances']))")
[ "$N" = "1" ] && { PASS=$((PASS+1)); echo "ok: no duplicate while instance active"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 1 instance after version upload, got $N"; }

# --- autostart on attribute value ---
WF4='class "Invoice"
autostart "attribute" {
  attribute = "Author"
  equals    = "boss"
}
step "Boss check" { group = "management" }'
BODY=$(python3 - "$WF4" <<'EOF'
import json,sys
print(json.dumps({"name":"AuthorBoss","script":sys.argv[1]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/workflows -d "$BODY")
ck "create autostart-attribute workflow" '"id"' "$R"
R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID2 -d "{\"attrs\":{\"$AID_AUTHOR\":\"boss\"}}")
R=$(curl -s -H "$AA" $B/api/documents/$DID2)
ck "workflow auto-started on attribute value" '"AuthorBoss"' "$R"
N=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print(len([i for i in d['instances'] if i['name']=='AuthorBoss']))")
R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID2 -d "{\"attrs\":{\"$AID_AUTHOR\":\"boss\"}}")
N2=$(curl -s -H "$AA" $B/api/documents/$DID2 | python3 -c "import json,sys;d=json.load(sys.stdin);print(len([i for i in d['instances'] if i['name']=='AuthorBoss']))")
[ "$N" = "1" ] && [ "$N2" = "1" ] && { PASS=$((PASS+1)); echo "ok: attribute trigger fires at most once"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 1 AuthorBoss instance, got $N then $N2"; }

# --- workflow update & delete ---
R=$(curl -s -X PUT -H "$AA" $B/api/workflows/$WFID2 -d '{"name":"Delivery","script":"class \"Invoice\"\nstep \"Attach\" { group = \"accounting\" link = \"required\" }"}')
ck "editor updates workflow" '"id"' "$R"
R=$(curl -s -H "$AA" $B/api/workflows -d '{"name":"Temp","script":"step \"X\" { group = \"g\" }"}')
WTMP=$(echo "$R" | J "['id']")
R=$(curl -s -X DELETE -H "$AA" $B/api/workflows/$WTMP)
ck "editor deletes workflow" '"ok"' "$R"
R=$(curl -s -H "$AA" $B/api/workflows/$WTMP)
ck "deleted workflow gone" 'not found' "$R"

# --- document class immutable: no API accepts class change ---
R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID -d "{\"title\":\"INV-001-renamed\",\"class_id\":$CID}")
CLS=$(curl -s -H "$AA" $B/api/documents/$DID | J "['class_id']")
[ "$CLS" = "$CID2" ] && { PASS=$((PASS+1)); echo "ok: document class cannot be changed"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: document class changed to $CLS"; }

# --- class with documents cannot be deleted ---
R=$(curl -s -X DELETE -H "$AA" $B/api/classes/$CID2)
ck "class with documents undeletable" 'has documents' "$R"
R=$(curl -s -X DELETE -H "$AA" $B/api/classes/$CID)
ck "class with children undeletable" 'child classes' "$R"

# --- notifications: mark read ---
R=$(curl -s -H "$AB" $B/api/notifications)
UN=$(echo "$R" | J "['unread']")
[ "$UN" -ge 2 ] && { PASS=$((PASS+1)); echo "ok: bob has unread notifications ($UN)"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected unread>=2, got $UN"; }
R=$(curl -s -H "$AB" $B/api/notifications/read -d '{}')
R=$(curl -s -H "$AB" $B/api/notifications)
ck "mark all read" '"unread":0' "$R"

# --- admin can do everything: see all docs ---
R=$(curl -s -H "$A" $B/api/documents)
ck "admin sees all documents" 'INV-001' "$R"

# =========================================================================
# enhanced requirements
# =========================================================================

# --- per-group folder hierarchies ---
R=$(curl -s -H "$AA" $B/api/groups/$GID1/folders -d '{"name":"Invoices"}')
ck "alice creates folder Invoices" '"id"' "$R"
FID1=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/groups/$GID1/folders -d "{\"name\":\"2026\",\"parent_id\":$FID1}")
ck "alice creates subfolder 2026" '"id"' "$R"
FID2=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/groups/$GID1/folders -d '{"name":"Invoices"}')
ck "duplicate folder name rejected" 'already exists' "$R"
R=$(curl -s -H "$AC" $B/api/groups/$GID1/folders)
ck "non-member cannot browse group folders" 'not a member' "$R"

# bob becomes read-only member of accounting (keeps write in management)
R=$(curl -s -X PUT -H "$A" $B/api/users/$UB -d "{\"is_admin\":false,\"is_editor\":false,\"group_ids\":[{\"id\":$GID2,\"access\":\"write\"},{\"id\":$GID1,\"access\":\"read\"}]}")
ck "bob gets read-only accounting membership" '"access":"read"' "$R"
R=$(curl -s -H "$AB" $B/api/groups/$GID1/folders)
ck "read member can browse folders" 'Invoices' "$R"
ck "access reported as read" '"access":"read"' "$R"
R=$(curl -s -H "$AB" $B/api/groups/$GID1/folders -d '{"name":"Nope"}')
ck "read-only member cannot create folders" 'write access' "$R"

R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID/folder -d "{\"group_id\":$GID1,\"folder_id\":$FID2}")
ck "alice files document into subfolder" '"ok"' "$R"
R=$(curl -s -H "$AA" $B/api/groups/$GID1/folders)
ck "document listed in group hierarchy" 'INV-001' "$R"
R=$(curl -s -X PUT -H "$AB" $B/api/documents/$DID/folder -d "{\"group_id\":$GID1,\"folder_id\":$FID1}")
ck "read-only member cannot file documents" 'write access' "$R"
R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID/folder -d "{\"group_id\":$GID1,\"folder_id\":$FID1}")
N=$(curl -s -H "$AA" $B/api/documents/$DID | python3 -c "import json,sys;print(len(json.load(sys.stdin)['folders']))")
[ "$N" = "1" ] && { PASS=$((PASS+1)); echo "ok: one folder placement per group"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 1 placement in group, got $N"; }

# class default folders (inherited by subclasses)
R=$(curl -s -H "$AA" $B/api/classes -d "{\"name\":\"Contract\",\"perms\":[{\"group_id\":$GID1}],\"folders\":[{\"group_id\":$GID1,\"folder_id\":$FID1}]}")
ck "class with default folder created" '"id"' "$R"
CID3=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/classes -d "{\"name\":\"NDA\",\"parent_id\":$CID3,\"perms\":[{\"group_id\":$GID1}]}")
CID4=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/classes/$CID4)
ck "subclass inherits default folder" '"inherited":true' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID4,\"title\":\"NDA-001\"}")
DND=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/documents/$DND)
ck "new document auto-filed via inherited class folder" "\"folder_id\":$FID1" "$R"

# deleting a folder moves contents up
R=$(curl -s -X DELETE -H "$AA" $B/api/folders/$FID2)
ck "folder deleted" '"ok"' "$R"

# --- workflow BPM: parallel steps + loop-back + lifecycle ---
WF5='workflow "Big Approval"
step "Review" { group = "accounting" }
parallel {
  step "Legal check"   { group = "accounting" }
  step "Finance check" { group = "management" }
}
step "Approve" {
  group = "management"
  back  = "Review"
}'
BODY=$(python3 - "$WF5" <<'EOF'
import json,sys
print(json.dumps({"name":"BigApproval","script":sys.argv[1]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/workflows -d "$BODY")
ck "parallel/back workflow accepted" '"id"' "$R"
WFID5=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/workflows -d '{"name":"BadBack","script":"step \"A\" { group = \"g\" back = \"Nope\" }"}')
ck "unknown back target rejected" 'must name an earlier step' "$R"
R=$(curl -s -H "$AA" $B/api/workflows -d '{"name":"EmptyPar","script":"parallel { }"}')
ck "empty parallel block rejected" 'declares no steps' "$R"

R=$(curl -s -X POST -H "$AA" $B/api/documents/$DID3/workflows/$WFID5/start)
IID5=$(echo "$R" | J "['instance_id']")
ck "start parallel workflow" '"instance_id"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete)
ck "alice completes Review" '"remaining":3' "$R"
N=$(curl -s -H "$AA" $B/api/documents/$DID3 | python3 -c "
import json,sys
d=json.load(sys.stdin)
i=[x for x in d['instances'] if x['id']==$IID5][0]
print(len([s for s in i['steps'] if s['current']]))")
[ "$N" = "2" ] && { PASS=$((PASS+1)); echo "ok: both parallel steps current"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 2 current steps, got $N"; }
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete -d '{"step_idx":2}')
ck "alice blocked on management parallel step" 'member of group' "$R"
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID5/complete -d '{"step_idx":2}')
ck "bob completes Finance check first (out of order)" '"remaining":2' "$R"
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID5/complete -d '{"step_idx":2}')
ck "already-done parallel step not completable again" 'not currently completable' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete)
ck "alice completes Legal check" '"remaining":1' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete -d '{"back":true}')
ck "alice cannot send back (wrong group)" 'member of group' "$R"
R=$(curl -s -X POST -H "$AB" $B/api/instances/$IID5/complete -d '{"back":true}')
ck "bob sends workflow back to Review" '"back_to_idx":0' "$R"
N=$(curl -s -H "$AA" $B/api/documents/$DID3 | python3 -c "
import json,sys
d=json.load(sys.stdin)
i=[x for x in d['instances'] if x['id']==$IID5][0]
print(len([s for s in i['steps'] if s['status']=='pending']))")
[ "$N" = "4" ] && { PASS=$((PASS+1)); echo "ok: loop-back reset all steps to pending"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 4 pending steps after back, got $N"; }

# cancel / restart / delete
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/cancel)
ck "cancel active instance" '"ok"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete)
ck "cancelled instance not completable" 'not active' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/cancel)
ck "cancel twice rejected" 'not active' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/restart)
ck "restart instance" '"ok"' "$R"
R=$(curl -s -X POST -H "$AA" $B/api/instances/$IID5/complete)
ck "restarted instance active again" '"remaining":3' "$R"
R=$(curl -s -X DELETE -H "$AB" $B/api/instances/$IID5)
ck "non-starter cannot delete instance" 'started the instance' "$R"
R=$(curl -s -X DELETE -H "$AA" $B/api/instances/$IID5)
ck "starter deletes instance" '"ok"' "$R"
N=$(curl -s -H "$AA" $B/api/documents/$DID3 | python3 -c "
import json,sys
d=json.load(sys.stdin)
print(len([x for x in d['instances'] if x['id']==$IID5]))")
[ "$N" = "0" ] && { PASS=$((PASS+1)); echo "ok: deleted instance gone"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: instance still present after delete"; }

# --- document search ---
R=$(curl -s -H "$AA" $B/api/documents/search -d '{"query":"version one"}')
ck "content search finds text from historic version" 'INV-001' "$R"
ck "content match reports version 1" '"content_matches":[1]' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d '{"query":"zzznotfound999"}')
ck "search without match returns empty" '[]' "$R"
# relevance: title match ranks above content match
DATA3=$(printf 'nothing to see' | base64)
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CID2,\"title\":\"hello title match\",\"attrs\":{\"$AID_AUTHOR\":\"x\",\"$AID_AMOUNT\":\"1\"},\"file\":{\"filename\":\"n.txt\",\"data\":\"$DATA3\"}}")
DHELLO=$(echo "$R" | J "['id']")
FIRST=$(curl -s -H "$AA" $B/api/documents/search -d '{"query":"hello"}' | J "[0]['id']")
[ "$FIRST" = "$DHELLO" ] && { PASS=$((PASS+1)); echo "ok: title match ranked above content match"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected doc $DHELLO first for 'hello', got $FIRST"; }
# conditions: AND / OR / attribute / creator / date / class incl. subclasses
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"logic\":\"and\",\"conditions\":[{\"type\":\"class\",\"class_id\":$CID2},{\"type\":\"attr\",\"name\":\"Author\",\"value\":\"boss\",\"op\":\"equals\"}]}")
ck "AND condition search (class + attr)" 'DELIVERY-001' "$R"
N=$(echo "$R" | python3 -c "import json,sys;print(len(json.load(sys.stdin)))")
[ "$N" = "1" ] && { PASS=$((PASS+1)); echo "ok: AND search matched exactly one"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 1 AND result, got $N"; }
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"logic\":\"or\",\"conditions\":[{\"type\":\"attr\",\"name\":\"Amount\",\"value\":\"250\",\"op\":\"equals\"},{\"type\":\"attr\",\"name\":\"Author\",\"value\":\"boss\",\"op\":\"equals\"}]}")
ck "OR condition matches first branch" 'INV-001' "$R"
ck "OR condition matches second branch" 'DELIVERY-001' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d '{"conditions":[{"type":"created_by","value":"alice"}]}')
ck "created-by condition" 'INV-001' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d '{"conditions":[{"type":"created_at","from":"2000-01-01","to":"2000-01-02"}]}')
ck "created-at range excludes everything old" '[]' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"conditions\":[{\"type\":\"class\",\"class_id\":$CID}]}")
ck "class condition includes subclass documents" 'INV-001' "$R"
# free-form query matches class name too
R=$(curl -s -H "$AA" $B/api/documents/search -d '{"query":"NDA"}')
ck "free-form matches class name / title" 'NDA-001' "$R"

# --- saved filters (hierarchy, group assignment, separate edit right) ---
R=$(curl -s -H "$AC" $B/api/filters -d '{"name":"My stuff","definition":"{\"query\":\"x\"}"}')
ck "carol saves personal filter" '"id"' "$R"
PFID=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AC" $B/api/filters)
ck "personal filter listed" 'My stuff' "$R"
R=$(curl -s -H "$AB" $B/api/filters -d "{\"name\":\"Mgmt\",\"group_id\":$GID2,\"definition\":\"{}\"}")
ck "group member without editor right cannot save group filter" 'may not edit' "$R"
# carol is NOT a member of management but becomes its filter editor
R=$(curl -s -X PUT -H "$A" $B/api/users/$UC -d "{\"is_admin\":false,\"is_editor\":false,\"filter_editor_group_ids\":[$GID2]}")
ck "admin grants carol the filter-editor right" '"filter_editor_group_ids":['"$GID2"']' "$R"
R=$(curl -s -H "$AC" $B/api/filters -d "{\"name\":\"Approved invoices\",\"group_id\":$GID2,\"definition\":\"{\\\"logic\\\":\\\"and\\\"}\"}")
ck "filter editor saves group filter" '"id"' "$R"
GFID=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AC" $B/api/filters -d "{\"name\":\"Folder A\",\"group_id\":$GID2,\"is_folder\":true}")
FFID=$(echo "$R" | J "['id']")
ck "filter folder created" '"id"' "$R"
R=$(curl -s -X PUT -H "$AC" $B/api/filters/$GFID -d "{\"parent_id\":$FFID,\"position\":0}")
ck "filter moved into folder (drag & drop)" '"ok"' "$R"
R=$(curl -s -H "$AB" $B/api/filters)
ck "group member sees group filters" 'Approved invoices' "$R"
ck "group member cannot edit them" '"can_edit":false' "$R"
R=$(curl -s -X PUT -H "$AB" $B/api/filters/$GFID -d '{"name":"hijack"}')
ck "member without right cannot rename group filter" 'may not edit' "$R"
R=$(curl -s -X DELETE -H "$AC" $B/api/filters/$FFID)
ck "folder delete removes contents" '"ok"' "$R"
R=$(curl -s -H "$AC" $B/api/filters)
N=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print(sum(len(g['filters']) for g in d['groups'] if g['group_id']==$GID2))")
[ "$N" = "0" ] && { PASS=$((PASS+1)); echo "ok: recursive filter-folder delete"; } \
  || { FAIL=$((FAIL+1)); echo "FAIL: expected 0 filters left in group, got $N"; }

# --- attribute prefill on upload ---
DATA4=$(printf 'Author: Jane Doe\nAmount = 42.5\nsome text' | base64)
R=$(curl -s -H "$AA" $B/api/prefill -d "{\"class_id\":$CID2,\"filename\":\"report_2026-01-15.txt\",\"data\":\"$DATA4\"}")
ck "prefill detects text attribute" 'Jane Doe' "$R"
ck "prefill detects number attribute" '42.5' "$R"
ck "prefill detects date from filename" '2026-01-15' "$R"
DATA5=$(printf 'Author,Amount\nBob,7\n' | base64)
R=$(curl -s -H "$AA" $B/api/prefill -d "{\"class_id\":$CID2,\"filename\":\"list.csv\",\"data\":\"$DATA5\"}")
ck "prefill reads CSV header/value" '"Bob"' "$R"
DATA6=$(printf 'unrelated content' | base64)
R=$(curl -s -H "$AA" $B/api/prefill -d "{\"class_id\":$CID2,\"filename\":\"x.txt\",\"data\":\"$DATA6\"}")
ck "prefill finds nothing in unrelated file" '"count":0' "$R"

# =========================================================================
# extended attribute types (enum / int / uint / float, min/max) + violations
# =========================================================================
BODY=$(python3 - "$UA" <<'EOF'
import json,sys
ua=int(sys.argv[1])
print(json.dumps({"name":"Ticket","perms":[{"user_id":ua}],"attrs":[
  {"name":"Priority","type":"enum","enum_values":["low","medium","high"],"required":True},
  {"name":"Hours","type":"uint","min":0,"max":40}
]}))
EOF
)
R=$(curl -s -H "$AA" $B/api/classes -d "$BODY")
ck "editor creates class with enum + uint attrs" '"id"' "$R"
CIDT=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AA" $B/api/classes/$CIDT)
ck "class exposes enum_values and min/max" '"enum_values":["low","medium","high"]' "$R"
AID_PRI=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print([a['id'] for a in d['attrs'] if a['name']=='Priority'][0])")
AID_HRS=$(echo "$R" | python3 -c "import json,sys;d=json.load(sys.stdin);print([a['id'] for a in d['attrs'] if a['name']=='Hours'][0])")

R=$(curl -s -H "$AA" $B/api/classes -d '{"name":"BadEnum","attrs":[{"name":"X","type":"enum","enum_values":[]}]}')
ck "enum attribute without values rejected" 'at least one allowed value' "$R"

R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CIDT,\"title\":\"T1\",\"attrs\":{\"$AID_PRI\":\"urgent\"}}")
ck "invalid enum value rejected" 'not one of the allowed values' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CIDT,\"title\":\"T1\",\"attrs\":{\"$AID_PRI\":\"low\",\"$AID_HRS\":\"-1\"}}")
ck "negative uint rejected" 'must not be negative' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CIDT,\"title\":\"T1\",\"attrs\":{\"$AID_PRI\":\"low\",\"$AID_HRS\":\"999\"}}")
ck "out-of-range uint rejected" 'above the maximum' "$R"
R=$(curl -s -H "$AA" $B/api/documents -d "{\"class_id\":$CIDT,\"title\":\"T1\",\"attrs\":{\"$AID_PRI\":\"low\",\"$AID_HRS\":\"5\"}}")
ck "valid enum + uint document created" '"id"' "$R"
R=$(curl -s -H "$AA" $B/api/classes/$CIDT/violations)
ck "no violations yet" '[]' "$R"

# tighten the class's constraint after the document exists -> a violation appears
R=$(curl -s -X PUT -H "$AA" $B/api/classes/$CIDT -d '{"name":"Ticket","attrs":[{"name":"Priority","type":"enum","enum_values":["low","medium","high"],"required":true},{"name":"Hours","type":"uint","min":0,"max":3}]}')
ck "class attributes updated (tightened Hours max)" '"id"' "$R"
R=$(curl -s -H "$AA" $B/api/classes/$CIDT/violations)
ck "tightened constraint surfaces as a violation" 'above the maximum' "$R"
R=$(curl -s -H "$AB" $B/api/classes/$CIDT/violations)
ck "non-editor cannot view violations" 'editor role required' "$R"

# =========================================================================
# private per-user folder hierarchies
# =========================================================================
R=$(curl -s -H "$AA" $B/api/users/$UA/folders -d '{"name":"My Drafts"}')
ck "alice creates a folder in her own private hierarchy" '"id"' "$R"
PFID1=$(echo "$R" | J "['id']")
R=$(curl -s -H "$AC" $B/api/users/$UA/folders -d '{"name":"Nope"}')
ck "another user cannot create folders in alice's private hierarchy" 'own private hierarchy' "$R"
R=$(curl -s -H "$AC" $B/api/users/$UA/folders)
ck "non-owner/non-admin/non-editor cannot browse alice's private folders" 'private folder hierarchy' "$R"
R=$(curl -s -H "$A" $B/api/users/$UA/folders)
ck "admin can browse alice's private folders" 'My Drafts' "$R"

R=$(curl -s -X PUT -H "$AA" $B/api/documents/$DID/folder -d "{\"user_id\":$UA,\"folder_id\":$PFID1}")
ck "alice files a document into her own private folder" '"ok"' "$R"
R=$(curl -s -H "$AA" $B/api/users/$UA/folders)
ck "document listed in alice's private hierarchy" 'INV-001' "$R"
R=$(curl -s -X PUT -H "$AB" $B/api/documents/$DID/folder -d "{\"user_id\":$UA,\"folder_id\":$PFID1}")
ck "bob cannot file into alice's private hierarchy" 'own private hierarchy' "$R"

# =========================================================================
# filter: document is in the hierarchy of a group / a user
# =========================================================================
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"conditions\":[{\"type\":\"hierarchy\",\"scope\":\"group\",\"id\":$GID1}]}")
ck "hierarchy filter matches group folder placement" 'INV-001' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"conditions\":[{\"type\":\"hierarchy\",\"scope\":\"user\",\"id\":$UA}]}")
ck "hierarchy filter matches personal folder placement" 'INV-001' "$R"
R=$(curl -s -H "$AA" $B/api/documents/search -d "{\"conditions\":[{\"type\":\"hierarchy\",\"scope\":\"group\",\"id\":$GID2}]}")
ck "hierarchy filter excludes documents outside that group's folders" '[]' "$R"

# =========================================================================
# per-user keyboard shortcut settings
# =========================================================================
R=$(curl -s -H "$AA" $B/api/me/shortcuts)
ck "default shortcuts are empty overrides" '{"shortcuts":{}}' "$R"
R=$(curl -s -X PUT -H "$AA" $B/api/me/shortcuts -d '{"shortcuts":{"nav.documents":"g d"}}')
ck "save shortcut override" '"ok"' "$R"
R=$(curl -s -H "$AA" $B/api/me/shortcuts)
ck "shortcut override persisted" '"nav.documents":"g d"' "$R"
R=$(curl -s -H "$AB" $B/api/me/shortcuts)
ck "shortcut overrides are per-user (bob unaffected)" '{"shortcuts":{}}' "$R"

# =========================================================================
# OpenAPI documentation (separate, unauthenticated path — not linked in the app)
# =========================================================================
R=$(curl -s $B/api-docs.json)
ck "openapi spec is unauthenticated" '"openapi":"3.0.3"' "$R"
ck "openapi spec documents /api/documents" '"/api/documents"' "$R"
R=$(curl -s $B/api-docs)
ck "api docs viewer page served" 'DMS API documentation' "$R"

# --- static frontend served ---
R=$(curl -s $B/)
ck "index.html served" 'DMS' "$R"
R=$(curl -s $B/app.js | head -1)
ck "app.js served" 'use strict' "$R"

echo
echo "PASS=$PASS FAIL=$FAIL"
exit $FAIL
