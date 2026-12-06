# Decals: decisions, measurements and rejected variants

The RoadDecals layer -- `DecalsOp.cpp`, `DecalClaimTable`, `DecalCutSelection`, `DecalColorField`,
`DecalEndKinship`, `DecalOverlapStats`, `DecalReport`, `RoadLaneGeometry` -- carries its rules as short
present-tense comments. The history behind each rule lives here: what was measured, what was tried and why
it lost. A comment in the code points here with its tag, `[D7]`. Numbers below were read off the two
reference roads of the September 2026 work (the interchange, RoadActor26, and RoadActor77) unless a test
is named; a test name means the number is pinned by the suite.

## D1 -- Placement: lanes take the room still free, in priority order, every piece kept (2026-09)

Rules tried on the interchange before this one, and why each lost:

- PER TRIANGLE (keep the best N of whoever covers a triangle): a lane came out in dashes, because the bar it
  had to clear changed along its own path.
- PER ZONE (drop a lane over a whole over-covered region): threw away room the lane could have used.
- WHOLE LANE (a lane that does not fit is not drawn): left no seam for the fade to hold on to, so every edge
  was hard.
- REFUSING SHORT PIECES: left bare ground whose border was the hardest line on the road. A piece inside its
  own fade reads as a rut trailing off, which is better than asphalt with a hard border.

Order within the placement: TrafficPriority first (the author's statement), then BLOCKED AREA (how many of
the lane's own triangles are already full, lowest first, so lanes that still fit whole are placed while they
still fit), then slot. The second key used to be the polygon's position in the actor, which is arbitrary from
the outside and made two builds of one road disagree. Greedy, not optimal; the slot as last key keeps it
deterministic. Pinned by MetaRoad.Decal.OverlapBudget.

## D2 -- The cap + 1 ceiling on every exception (user's rule, 2026-09-08)

Tails and restored short cuts are each right on their own; stacked on one triangle they were not: six decals
on the interchange's joint at a cap of two. The user's rule: at a cap of N a rare, special case may reach
N + 1, never more. So no rule adds a claim to a triangle already carrying cap + 1, and the after-cut
histogram (`FDecalCutReport::AfterCut`, `TrianglesAboveCeiling`, `HeldAtCeiling`) is printed on every build
because it was not so once. The RoadActor26 cap-2 reference deliberately moved: worst 3, 0 above cap + 1,
24 held. Pinned by MetaRoad.Decal.ShortCutsRestored (the four-way crossing leg).

## D3 -- Short cuts are given back (2026-09)

A cut always removes a rut; the length decides what it buys. Measured at the merge the user was looking at:
a region of eleven triangles bought eleven claims of overdraw and cost a twelve-metre hole in a rut nobody
else drew. Below MinCutLength the region is drawn after all, before the commit and the seams, so it is
simply never a cut. Exception to the exception: a HIDDEN hole is no hole -- where kept survivors draw this
lane's rut over most of the region (coincident at all three corners, see D7) the claim would only stack a
copy; the eight lanes leaving the interchange's joint were one rut there, and each of their short losses at
the joint came back on top of it until this was added. Pinned by MetaRoad.Decal.ShortCutsRestored.

## D4 -- The seam fade, by whether a survivor can take it up (cap-1 work, 2026-09)

The cut fade dims a lane towards its seam and the share re-normalises the survivors over what the lane
still draws, so at a cap of two the strength the fade lets go is taken up by whoever shares the triangle.
At a cap of ONE nobody does, and the same fade dimmed every rut to nothing before every seam: 934 of 1039
seam corners off the sum on the interchange, on a road whose ends were exact. Hence the seam kinds
(`AccumulateSeamFade`): compensated (a survivor draws both sides) fades as always; uncompensated fades by one
minus how far the survivors beyond CONTINUE the rut -- handed over whole at a merge, ending in a stranger's
territory across the lane.

Beside a nearly PARALLEL survivor three variants were rendered: hard (a needle with a razor edge), faded over
the cut's radius (the whole strip dark, being within three metres of its own edge everywhere), faded at the
seam's own vertices only (right, but the strip jumped to full where its seam ended, one triangle apart, at
the end of every sister overlap). Kept: the seam vertices carry the fade in proportion to how much of its
width the lane is missing there, nothing beyond them. A ring vertex carries nothing: a lane's end is a
handover, exact by the end rules (D8), and dimming it against the next lane's start was a step at the cap of
every cut lane. Pinned by MetaRoad.Decal.CapOneSeams and MetaRoad.Decal.CutFadeRenormalises.

## D5 -- Tails at joints, cap 1 only (user's rule, 2026-09)

The loser of a fork loses everything under the winner, which right after the joint is all of it, so its rut
began some metres out from nothing. The user's rule for a cap of 1: two decals may overlap where the
alternative is a rut severed from its joint, and nowhere else -- one tail per joint and direction, the
direction read from the geometry (the spline's direction at the ring), never from authoring order. At two
and more the user has accepted the road as it is, so tails must not move a vertex of it. Pinned by
MetaRoad.Decal.TailsAtJoints.

## D6 -- Whole width only, cap 1 (user's verdict after six screenshots, 2026-09)

Beside a sister a lane keeps a strip of its width, a wedge from nothing at the joint to most of the lane far
out. Whatever colour the strip gets it is a needle or a ghost, and beside a sister drawn whole it reads as a
step in brightness -- the interchange's fan, three renderings later, with the tracks of lanes 4, 5 and 6 side
by side at three strengths. So a lane is drawn only where it lacks at most half a track of its width. Width
is measured as coverage of the lane's cross-section by its kept triangles in the lane's own plane (station,
Alpha0), not off the vertices within a window along the lane: a seven-metre triangle of a whole lane put its
far corner outside the window and the interchange's main road lost fifty metres of a lane it had never been
cut from. The ground given up stays bare (the sisters' ruts are the direction's rut) and is not a short cut
to give back. Pinned by MetaRoad.Decal.CapOneSeams (the whole-width legs).

## D7 -- When two ruts are one rut: track width and crossing angle (2026-09)

Scaled to the width of a TRACK (50 cm), the division between two ruts ends where the ruts stop overlapping:
two lanes parting from one joint at 2.6 degrees divide each other for about ten metres. By the LANE width
(`1 - |dAlpha0|`) the same pair kept dividing for 77 m, both ruts at half strength the whole way, with a step
from half to full where one lane's territory ended beside the other -- every step measured on the
interchange sat on such an edge. A track width equal to the lane width reproduces the old fall-off, which
is how the switch is checked not to have changed the formula.

The fall-off says nothing about DIRECTION. Two lanes crossing at forty degrees have frames that agree along
a diagonal through the crossing; on lane-wide triangles the division landed on the corners where one lane's
edge crossed the other's -- both textures empty there, coincidence a perfect 1 -- and the vertex painted
half a decal across twenty thousand square centimetres of rut nothing overlapped. Every mid-decal step left
after the track-width rule sat on such a corner, at 23 to 53 degrees, while the merges all read under half
a degree. Hence the angle gate: whole below half of CrossingAngleDeg (20), gone at the angle. Two tyre tracks
crossing then simply cross, darker where they meet. CoincidentFloor = 0.9 is where the cut's "does a
survivor already draw this rut" and the tails' "is this direction represented" both ask. Pinned by
MetaRoad.Decal.CoincidenceByTrackWidth and MetaRoad.Decal.CoincidenceByAngle.

## D8 -- End kinship is a JOINT, not a direction (2026-09)

At a decal's own end only its kin may divide its strength. Two cases isolate the rule: one lane becoming two
that part (dividing between them continues the lane's strength -- right), and two adjacent lanes each
spawning a lane that happen to run slightly over one another (the overlap is real, but it starts at the
decals' own ends, so each began at half strength where its predecessor finished at full -- the defect).

The first version was a DIRECTED "best parent" and shipped two silent holes: it required the two rings to be
of opposite kind (one lane's end against another's beginning), which nothing guarantees -- two splines drawn
into a common point meet end to end, two drawn out of one meet beginning to beginning, and the mesh carries
no record of which way the tool was dragged; and it kept a single best partner per ring, so at a joint of
three the third lane was dropped. The symptom was "some joints exact and some doubled, with no pattern".
Now a joint is a set of lane ends whose cap rings abut -- two shared vertices within one spline, one across
splines, or caps in the same place; see D21 --
every end at a joint is kin of every other, and the relation is symmetric. Accepted price: in the second
case the two decals ignore each other near their ends and the ground reads brighter there until the ordinary
rule takes over -- a break in colour reads as a bug, a short stretch of extra brightness does not. The radius
is OverlapVertexColorSmoothRadius (the end-kinship radius, not a smoothing radius). Pinned by
MetaRoad.Decal.EndKinship, MetaRoad.Decal.EndKinshipFacingEnds, MetaRoad.Decal.FanFromOneJoint.

## D9 -- The colour field: per-vertex mean, cut seams exact, ends averaged apart (2026-09)

The share is a partition of one TRIANGLE's decals; written per corner it renders as wedges radiating from
single points. The mean over a vertex's own triangles smooths that at the price of the sum drifting where the
cover changes. Rejected, each for a measured reason: pinning every overlapped vertex to its corner value
(re-froze the facets), relaxing free vertices by neighbour averaging (a triple overlap summed to 1.9), and a
per-ring pin of the strongest division (dimmed the lone triangles beside a joint; applied only with the split
off, deleted in the review). Kept: a cut seam vertex takes the exact corner value (there the error draws a
line), and where another lane ENDS inside this one the two sides of that end are averaged apart
(bSplitAverageAtEnds), which is what holds the sum at exactly one on a cap ring: X read 1.25 before the cap
and 0.75 after it with one mean. Averaging by AREA is the least-squares answer to the paint deviation the
probe measures, so it can only lower it (see D22). Pinned by MetaRoad.Decal.SplitAverageAtEnds,
MetaRoad.Decal.AverageByArea, MetaRoad.Decal.OverlapBudget.

## D10 -- The probes ask the rule, never re-derive it (2026-09)

The dimming probe once spelled the share out as `1 - 1/Cover`, a second copy of a formula that had stopped
being the rule, and went on reporting a halving the mesh no longer contained: 0.50 reported against 0.946
written. A diagnostic that describes the code it was written beside rather than the code that runs is worse
than none, because it is believed; it sent the investigation down two wrong paths. Every probe number now
comes from `FDecalColorField` (`Share`, `WidthMask`, `SeamFadeAt`, `Resolve`) -- the same object the mesh
writer asks. Likewise the CUT corners: the partition probe used to skip them on the grounds that a fading
decal is meant to leave the sum under one, which was true and was the defect (nothing gave the survivors what
the fade took away). They are measured apart now, and the corners on seams nobody takes up are counted apart
again, because there the sum is meant to fall.

## D11 -- The overlap histogram describes the road, not the setting (2026-09)

Measured BEFORE the budget runs, per base-mesh triangle (the unit the budget can act on), interior not
counted (it is one submesh over triangles no polygon claims). Guessed first, the answer is always "cap it at
2"; on the ring road this was written against that would have removed six claims out of twelve hundred. On
the interchange the deepest stack was nine and a cap of 3 refused 13 % of the claims. The tail is never
lumped into an "x4+", because the lumped tail hides exactly the numbers that choose N. With the exceptions off
(no tails, no restored cuts) the claims the histogram predicts a cap would refuse are a LOWER BOUND on the cut's
`DroppedClaims`: the placement keeps at most N per triangle, so it can only drop more. Tails and restored cuts
give claims back over the cap, so with them on the drop can fall below the prediction. The two numbers are
reached by different code over the same data, which is what makes "the cap did what the histogram said"
checkable. Pinned by MetaRoad.Decal.OverlapHistogram.

## D12 -- The junction interior takes the same mask (review, 2026-09-09)

The interior submesh used to be painted hard white, which put a step wherever the interior met a lane decal
the mask had faded -- and the interior is the middle of a junction, exactly where the fade is deepest. It
now goes through the same writer with a share of 1: the OverlapVertexColorDefault a lone lane writes.

## D13 -- Two radii: the end-kinship radius and the cut fade radius (2026-09)

They were one setting, which made the cut untunable: widening the fade spread the end rule over the whole
lane. OverlapVertexColorSmoothRadius decides how far from a lane end kinship still weighs (D8);
DecalCutFadeRadius how far a cut decal fades (D4).

## D14 -- Deleted in the review of 2026-09-09 (commit 9dd5a87)

- `DecalFringe`: a measurer of blend edges (where the share would still step) that ran three passes on
  every build for a variant of the rule that was measured and rejected; 458 lines plus 198 test lines, and
  three ruler assertions in CoincidenceByTrackWidth that depended on it.
- Squeezed lanes (`bKeepSqueezedLanes`): a cap-1 exception superseded by tails (D5) and whole width (D6).
- `bDimOnlyNearEnds` ("THE EXPERIMENT"): dimming restricted to the end zones; its one witness moved to
  MetaRoad.Decal.FanFromOneJoint.
- The joint-ring pin (D9) and the placement run-split, which fed one log number nobody read.
- `RawCoverage`, `SurfacePolys`, `ResolveWeakest`, an unreachable `else` in the share and a `break` in the
  placement.

## D15 -- The review's own guards (2026-09-09)

Every refactoring step is verified by `meta.road.BuildFingerprint 1`: the RoadDecals layer's positions,
topology, UVs and vertex colours hashed per leg on RoadActor26 and RoadActor77 at caps 1 and 2 (twelve
legs), byte-identical to the baseline taken before step 0; every instrument line and dump compared
line by line from step 3 on; the numbers the tests print compared from step 8 on. Steps 0-9 are commits
9dd5a87, d00f5aa, a75d0e1, 8c55872, 01137b2, e0ec3de, 7914839, 10134e5, e3c982b and 62d285b; the decisions
that follow (D23 on) each have their own commit and, where the mesh changes, a deliberately re-taken baseline.

## D16 -- One spelling: the keys, the polygon gate, the lane geometry (review step 1, 2026-09)

- Keys: a claim (triangle, decal) and a lane vertex (decal, vertex) both travelled as a uint64 packed by hand
  at every call site, in two different orders; one written where the other belonged was a silent lookup miss
  -- no fade, no error, a hard cut edge nobody could trace. FDecalClaimKey and FDecalLaneVertexKey
  (DecalKeys.h) make the mix-up a compile error and give the pair back its two names.
- The polygon gate: the emit loop carried an inline copy of the claim table's polygon gate that tested only
  GetPtr<FRoadZoneDriving>() and had lost the !IsPolyline() half, so an open chain carrying a driving zone
  would have been admitted -- harmless only because a feature line's zone never resolves, which nothing
  guarantees. The gate is asked once, in BuildDecalClaimTable; the emit loop asks Table.Slot.
- The lane geometry: tangent, angle, adjacency, regions, centroid, area and segment distance were lambdas
  re-written wherever a rule needed them -- four spellings of the tangent alone -- and the copies drifted in
  the details that decide a fade: one clamped the dot product and one did not, one handled a vanishing
  derivative and three returned a zero vector. LaneGeom (RoadLaneGeometry.h) is the one spelling.

## D17 -- Submesh vertices are appended on demand (2026-09)

The decal layer is a mesh per polygon, not the one whole-graph mesh the Pattern-A ops build. Copying every
graph vertex into each submesh costs Theta(polygons x vertices): with sixty decal-bearing lanes over a
densified surface that is millions of vertices and hundreds of megabytes, almost all of them isolated and
never referenced by a triangle. CompactInPlace does not drop an appended-but-unreferenced vertex (it only
closes index gaps) and AppendMesh copies every live vertex, so they would survive into the final decal mesh.
Hence vertices are appended only for the triangles a submesh keeps, in the per-polygon submeshes and the
junction interior's alike. The price: a submesh vertex id no longer equals its arrangement VID, which nothing
in the writer needs -- InsertTriangle takes the base mesh's TID, and SetUVLayers and the material lookup
resolve through that TID against BaseData, never through local vertex ids.

## D18 -- Track-width scaling uses the wider of the two lanes (2026-09)

`DecalRutCoincidence` turns `|dAlpha0|` into a physical distance by multiplying by a lane width, then
divides by the track width. Scaled by each lane's own width, a lane tapered to nothing -- whose Alpha0 is
noise; measured at 2.63 on a 0.56 cm lane on the interchange -- would sit "within a track" of every
neighbour and divide their decals, while the width mask had already faded its own decal away. So the scale
is the wider of the two lanes' widths at the vertex: a sliver cannot make its neighbour divide. Not pinned
by a test.

## D19 -- Tails: the rut-leaves-ring test asks the lost triangles; direction is judged by angle (2026-09)

Two questions inside the tail rule (D5), each with a variant that lost on the interchange's eight-way fan:

- Does the rut still leave the ring? Asking the KEPT triangles ("does one at the ring span the centre
  line?") is answered yes by every loser at a fan: the rings there are turned against one another, so each
  loser keeps a wedge between its ring and the winner's that hugs its whole ring, and its rut dives under
  the winner half a metre out all the same. The rule asks the LOST triangles: the rut leaves the ring when
  no lost triangle within the ring's span of it spans the lane's centre line.
- Is this direction already represented at the joint? Judged by the track-width coincidence rule (D7) the
  six lanes leaving within fourteen degrees of one another were six ruts -- their ruts do part within
  metres, which is true and beside the point -- so every one got a tail and four ruts stacked on the core.
  The rule reads direction from the geometry: another ring sharing a vertex with this one and sitting on
  it, whose rut leaves the joint within CrossingAngleDeg of this lane's direction, represents it. Pinned by
  MetaRoad.Decal.TailsAtJoints (the fan-within-the-crossing-angle leg).

## D20 -- The share is an equal split weighed by coincidence; the two weighted alternatives (2026-09)

FDecalColorField::Share is one over the weighed head count: 1 for the decal itself plus, for every other kept
claim on the triangle, its rut coincidence with this decal (D7) times what the cut still lets it draw (D4). Fully
coincident decals weigh 1 each and partition one decal's strength exactly, at every point of the triangle and not
only deep inside the overlap; decals whose ruts land in different places weigh less and neither pays for the
other. Two weighted alternatives were tried and lost:

- `own weight / total` is an exact partition, but the weight is how deep the vertex sits inside its lane, so it
  goes to zero at the lane's own rim: a decal came out dark along its own edges wherever anything overlapped it.
- `1 / max(1, total)` avoids that but stops being a partition: where a vertex lies on both lanes' rims every
  weight is about 0, max() returns 1, and both decals draw at full strength, the sum reaching 2. Caught at once
  by MetaRoad.Decal.OverlapBudget.

A stale paragraph in the same function still argued against the equal split from the presence-weighted era
(entering an overlap with presences 1.0 and 0.2 it would hand out 0.83 twice, 1.67 in total, the doubled band
at a fan-out); it is recorded here because it disagreed with the code beneath it. Pinned by
MetaRoad.Decal.OverlapBudget.

## D21 -- When two cap rings abut: the shared-vertex threshold and the same-place test (2026-09)

Within one spline two shared vertices, a shared edge: lanes side by side share the single vertex where their
boundaries meet, so a one-vertex test would make every lane of a road kin of its neighbour, the second case of
D8, the one the rule exists to keep apart. Across different splines one shared vertex is enough, and this was
the missing case: roads fanning out of a common point meet it at three different angles, so their caps are three
different segments sharing nothing but that point; the rings had exactly one vertex in common, failed the test,
and the three decals were left with no kin, at which point the end rule does not merely decline to help, it
cancels the ordinary division (Share -> 1 at the ring). Measured on a three-way fan that overlaps immediately:
the sum over one triangle reached 3.0.

The second way into a joint: the two caps sit in the same place. Sharing vertices requires the rings to have
welded onto the very same arrangement vertices; ends that meet at a joint but are staggered along S (what "they
start overlapping immediately" looks like, and the shape of most real merges) share nothing, so the vertex test
finds no kin and the division is cancelled again. A plain distance cannot separate caps stacked but staggered
along the road from caps adjacent across it (the same centimetres, pointing different ways), so the offset is
split in the ring's frame: the across component (along the ring; lanes side by side sit about half their
combined width apart there) is held to 0.4 of the narrower ring's span, the along component (perpendicular to
the ring; one end starting further on) gets 1.5 of the wider span, and both rings' frames must agree, because
with one frame alone two caps meeting at a sharp angle read as stacked in one and adjacent in the other.
Measured at a stagger of 220 cm on 350 cm lanes: a plain distance tolerance left the middle decal out of the
joint and the ground took 1.69 decals; the split reads it as one joint. Pinned by
MetaRoad.Decal.FanFromOneJoint (both legs: the welded fan and the 220 cm stagger).

## D22 -- Area weighting: the sliver's vote (2026-09)

Averaging by count gives a 17 cm sliver beside a lane-wide triangle the same vote, and right after a fork it
pulls the shared rut's vertex halfway to its own value: one decal at the joint, 1.7 one triangle in. By area the
ground painted with a compromise value is proportional to the triangle's area, so the area is the weight that
minimises it (the least-squares reading in D9); the weight is floored at 1 cm2 so a degenerate triangle never
leaves a vertex with no weight at all. Pinned by MetaRoad.Decal.AverageByArea.

## D23 -- Hard-wired: the two averaging switches; the end-kinship radius renamed (user's decisions, 2026-09-09)

Asked with the review's table of open questions, the user chose to hard-wire `bAverageByArea` and
`bSplitAverageAtEnds` ON and delete them: the off modes were the rejected variants of D9 and D22, kept only so the
two could be compared, and the comparison tests now pin the rule at the numbers it measured (MetaRoad.Decal.
AverageByArea: worst deviation below 0.23, at most 9 vertices over 0.10, the fan's joint below 1.26 -- by count
the same fixture read 0.245, 10 and 1.285; MetaRoad.Decal.SplitAverageAtEnds: worst |sum - 1| at an end below
0.1 -- one mean read 0.471). `OverlapVertexColorSmoothRadius` became `EndKinshipRadius` with a PropertyRedirect
in Config/Engine.ini, since after D14 the number has one meaning (D8, D13). The five diagnostic switches of the
mask stay, in Vertex Color | Diagnostics: an OFF removes one rule and attributes a dark patch in seconds.

## D24 -- A closed road's loop seam is not an end (user's decision, 2026-09-09)

A looped lane fills its BeginCapVertices with the seam where the spline closes and leaves EndCapVertices empty,
so every reader of "the lane's ends" -- end kinship (D8), the tails' rings (D5, D19), the split average and the
ring-owner map (D9), the seam fade's spared ring vertices (D4), the probes' end corners -- took the seam for an
end. The surface's cap edges already told the two apart (RegionUtils::FCapRef::bIsLoopSeam, by the spline's own
IsClosedLoop at the spline's own start or end; Lane.IsLoop() is a different question and had bitten three times
before), and the decal layer now asks the same predicate, IsLoopSeamCap, through one accessor, LaneGeom::CapRing,
which returns no ring for a seam. Measured on a ring with a road tangent to it at the seam: read as an end the
seam gave the ring's decal its whole strength within the end-kinship radius while the tangent road still divided
by it, one and a half decals' worth on the shared rut; read as interior the two divide as anywhere else. Changes
only closed roads. Pinned by MetaRoad.Decal.LoopSeamIsNotAnEnd.

## D25 -- A seam chord with no kept triangle across carries no fade (user's decision, 2026-09-09)

The seam is the set of edges of lost triangles whose both ends are kept vertices. Where the triangle across such an
edge is a kept one of the same lane the edge is a true border and is judged (D4); where it is not -- another lost
triangle, or ground outside the lane -- the edge is a chord across a thin cut or along the lane's edge, and it
used to keep the full fade as "compensated" for want of a side to judge. Counted first (step 10): on the
interchange 2 of 68 seam segments at a cap of 1, both of the only two "compensated" ones, and 30 of 258 at a cap
of 2; none on RoadActor77. The user chose to exclude them from the fade: a chord's vertices lie on the border
edges beside it, which set their fade, and a chord with full weight could only pull those vertices darker than
the judged edges would -- the cap-1 dark gap of D4 in miniature. They stay counted in the SEAM line. Measured
after the change: the reference roads' fingerprints did not move, so on them the chords' vertices were already
faded by the border edges beside them; the rule guards the case where they are not.

## D26 -- "The same joint" is one rule for the share and the tails (user's decision, 2026-09-09)

The end rule (D8, D21) groups lane ends into joints by shared vertices -- an edge within one spline, one vertex
across splines -- or by their caps sitting in the same place; the tails (D5, D19) judged "another rut already
leaves this joint my way" with a rule of their own, a ring sharing a vertex with this one and sitting on it. So
a pair of ends could be kin for the share and "not represented" for the tail: at a staggered joint, where the
second lane starts a little further along the first and their rings share no vertex, the second lane got a tail
on top of the first's rut. The user chose one rule: the tails ask FDecalEndKinship::AtSameJoint (its JointOf,
the union-find root of the end's ring) and keep their own direction gate. Kinship is built before the cut,
whether or not the mask is wanted. Changes cap-1 tails at staggered joints without a shared vertex; the reference roads have
none, and their fingerprints did not move. Pinned by MetaRoad.Decal.TailsAtJoints (the staggered-fan leg).

## D27 -- Coincidence is unset between polygons that have no lane frame to compare (user's decision, 2026-09-09)

DecalRutCoincidence answered 1 -- fully coincident -- for any pair with no lateral lane coordinate to compare: a
decal polygon that is not a lane (a closed spline's filled zone, say) against a lane, or two lanes at a vertex
where one has no frame. For the share that is the right default (two decals with nothing to say about each other
divide), but the cut read the same 1 as "a survivor already draws this rut": a non-lane decal under the cut hid
a lane's short cut as a duplicate, and represented a direction at a joint it does not leave. The user chose
TOptional: the function answers unset, the share reads it as 1, the cut and its report as 0. Changes only
non-lane decal polygons under the cut; the reference roads have none, and no fixture authors one, so this is not
pinned by a test -- the two defaults are the two `.Get()` calls.

## D28 -- The seam rule as one function, asked directly by a test (2026-09-09)

What a seam segment does with the victim's fade (D4, D25) was decided inline in AccumulateSeamFade, among the
mesh queries that measure it: the adjacency lookup for the triangle across, the survivors of both sides, the lane
tangents, the coincidence per survivor. Reaching any of its answers meant building a road whose cut produces that
exact shape, and two of the five -- a chord (D25, changed with no test at all) and the boundary of the withheld
mark that CheckHardEdges reads -- were pinned by nothing. JudgeSeamSegment now takes the four measured facts
(bBorder, bCompensated, Continued, Crossing) and returns the kind, the two fades and the withheld mark;
AccumulateSeamFade measures and applies. The measuring of Continued and Crossing stays behind the same two flags
the judgement reads them under, so the cap-2 path (nearly every segment compensated) does no tangent work.
Pinned by MetaRoad.Decal.SeamJudgement, which needs no world and no road, and on a real road by
MetaRoad.Decal.CapOneSeams.
