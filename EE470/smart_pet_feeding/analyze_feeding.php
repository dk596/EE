<?php
header('Content-Type: application/json');
date_default_timezone_set('America/Los_Angeles');
require_once 'db.php';

try {
    $records = $pdo->query(
        'SELECT duration_s, ATE_g FROM FeedingEvents WHERE code = 1 ORDER BY timestamp DESC, event_id DESC LIMIT 20'
    )->fetchAll(PDO::FETCH_ASSOC);

    if (count($records) < 2) {
        echo json_encode(['ok' => false, 'error' => 'Need at least 2 ATE (+1) events for comparison.']);
        exit;
    }

    $lines = [];
    $sumDur = 0;
    $sumAte = 0.0;

    foreach ($records as $i => $r) {
        $d = max(1, (int)$r['duration_s']);
        $a = (float)$r['ATE_g'];
        $label = $i === 0 ? 'Latest Meal' : "Previous Meal #{$i}";
        $lines[] = sprintf('- %s | Duration: %d s | Consumed: %.2f g | Speed: %.3f g/s', $label, (int)$r['duration_s'], $a, $a / $d);

        if ($i > 0) {
            $sumDur += max(0, (int)$r['duration_s']);
            $sumAte += $a;
        }
    }

    $prevCount = count($records) - 1;
    $latestDur = max(1, (int)$records[0]['duration_s']);
    $latestAte = (float)$records[0]['ATE_g'];

    $prompt = sprintf(
        "Compare the latest pet feeding event against the average of the previous %d events.\n\n"
        . "Latest Feeding Event:\n"
        . "- Duration: %d s (Avg: %.1f s)\n"
        . "- Consumed: %.2f g (Avg: %.2f g)\n"
        . "- Speed: %.2f g/s (Avg: %.2f g/s)\n\n"
        . "Last %d Meals (newest first):\n%s\n\n"
        . "Instructions:\n"
        . "1. Ignore timestamps and meal frequency—assume normal sequential meals at ~3 meals/day.\n"
        . "2. State clearly if the latest meal is NORMAL or UNUSUAL.\n"
        . "3. Briefly compare duration, grams consumed, and eating speed.\n"
        . "4. Note any unusual trends across recent meals.\n"
        . "5. Keep it to 4-6 sentences, plain text, no markdown headers.",
        $prevCount,
        $latestDur, $sumDur / $prevCount,
        $latestAte, $sumAte / $prevCount,
        $latestAte / $latestDur, $sumDur ? $sumAte / $sumDur : 0.0,
        count($records),
        implode("\n", $lines)
    );

    if (empty($GEMINI_API_KEY) || $GEMINI_API_KEY === 'YOUR_GEMINI_API_KEY_HERE') {
        throw new RuntimeException('Missing API key');
    }

    $ch = curl_init("https://generativelanguage.googleapis.com/v1beta/models/{$GEMINI_MODEL}:generateContent");
    curl_setopt_array($ch, [
        CURLOPT_POST           => true,
        CURLOPT_RETURNTRANSFER => true,
        CURLOPT_TIMEOUT        => 15,
        CURLOPT_HTTPHEADER     => ['Content-Type: application/json', 'x-goog-api-key: ' . $GEMINI_API_KEY],
        CURLOPT_POSTFIELDS     => json_encode(['contents' => [['parts' => [['text' => $prompt]]]]]),
    ]);

    $res = curl_exec($ch);
    $code = curl_getinfo($ch, CURLINFO_HTTP_CODE);
    curl_close($ch);

    $text = trim(json_decode($res ?: '', true)['candidates'][0]['content']['parts'][0]['text'] ?? '');
    if ($code !== 200 || $text === '') {
        throw new RuntimeException("Gemini HTTP {$code}");
    }

    echo json_encode(['ok' => true, 'analysis' => $text]);
} catch (Throwable $e) {
    http_response_code(502);
    echo json_encode(['ok' => false, 'error' => 'AI analysis is currently unavailable. Please try again.']);
}
