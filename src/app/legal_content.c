#include "legal_content.h"

/*
 * Full offline copies of Ember's privacy policy, community guidelines/terms,
 * and child safety standards. These must stay in sync with privacy.html,
 * terms.html, docs/privacy-policy.md, and docs/community-guidelines.md.
 * Kept in the binary so every legal/policy screen works without a network
 * connection or an external browser.
 */

static const LegalBlock LEGAL_PRIVACY_BLOCKS[] = {
    {LEGAL_BLOCK_META, "Effective date: December 29, 2026 · Last updated: December 29, 2026"},
    {LEGAL_BLOCK_CALLOUT, "The short version: Ember is a local-first, peer-to-peer messenger fo"
        "r adults aged 18 and over. The developer does not operate a server t"
        "hat receives your profile, messages, files, or calls, and does not i"
        "nclude analytics, advertising, or tracking SDKs. Your data is stored"
        " on your device and sent directly to the people you choose to commun"
        "icate with over the Tor network."},
    {LEGAL_BLOCK_PARAGRAPH, "This Privacy Policy explains how the Ember application for Android a"
        "nd related open-source software (collectively, “Ember”, “the a"
        "pp”, “we”, “us”, or “our”) handles information. Ember "
        "is developed by the BinaryInkTN project. If you have questions or re"
        "quests, contact us by email at overflowtn@gmail.com or through the E"
        "mber issue tracker."},
    {LEGAL_BLOCK_HEADING, "1. Information you provide and how it is used"},
    {LEGAL_BLOCK_SUBHEADING, "Profile and local account"},
    {LEGAL_BLOCK_PARAGRAPH, "When you set up Ember you may create a local profile containing disp"
        "lay name, username, status/presence, an optional “about” field, "
        "and accent color. This profile is stored locally on your device. No "
        "email address, phone number, password, or developer-operated account"
        " is required to use Ember. Your profile information is shared only w"
        "ith peers you add or communicate with, as needed to show who is spea"
        "king and to route friend requests and calls. To change profile detai"
        "ls, use Settings → Delete everything to erase the local profile an"
        "d create a new one."},
    {LEGAL_BLOCK_SUBHEADING, "Messages and content"},
    {LEGAL_BLOCK_PARAGRAPH, "Messages, replies, edits, pinned messages, attachments, photos, file"
        "s, and voice notes you send are stored locally in Ember’s encrypte"
        "d local database and transmitted directly to the intended recipients"
        ". Ember uses end-to-end encryption (X25519 key agreement, HKDF-SHA25"
        "6, and ChaCha20-Poly1305) for peer connections. The developer does n"
        "ot receive or store copies of your messages or files."},
    {LEGAL_BLOCK_SUBHEADING, "Calls and voice"},
    {LEGAL_BLOCK_PARAGRAPH, "Voice calls, voice notes, and related call signaling are handled bet"
        "ween participants. Audio is captured only when you start a call or r"
        "ecord a voice note. Calls and voice notes are transmitted to the par"
        "ticipants you choose. The developer does not operate a call server o"
        "r record your calls."},
    {LEGAL_BLOCK_SUBHEADING, "Friends, rooms, and activity"},
    {LEGAL_BLOCK_PARAGRAPH, "Friend requests, friend lists, servers/rooms, room membership inform"
        "ation, read receipts, typing indicators, pins, and activity summarie"
        "s are stored locally and exchanged with relevant peers or room parti"
        "cipants to provide the service."},
    {LEGAL_BLOCK_HEADING, "2. Device permissions and platform features"},
    {LEGAL_BLOCK_BULLET, "Microphone: used only when you record a voice note or join a voice c"
        "all. You can deny or revoke this permission in Android settings; voi"
        "ce features will not work without it."},
    {LEGAL_BLOCK_BULLET, "Internet and network state: used to connect to the Tor network and c"
        "ommunicate with peers, and to detect connectivity changes."},
    {LEGAL_BLOCK_BULLET, "Biometric authentication: used only if you enable biometric unlock. "
        "Biometric data is handled by your device’s secure hardware and is "
        "never sent to Ember or the developer."},
    {LEGAL_BLOCK_BULLET, "Camera, photos, files, and QR codes: Ember has no direct camera, con"
        "tacts, or storage permission for your media library. When you choose"
        " to attach a file, take a photo, or scan a QR code, the action is ha"
        "ndled through Android’s system picker or camera app, and only the "
        "item you select is passed to Ember."},
    {LEGAL_BLOCK_PARAGRAPH, "Ember does not request location, contacts, calendar, SMS, call-log, "
        "or advertising permissions."},
    {LEGAL_BLOCK_HEADING, "3. How information is shared"},
    {LEGAL_BLOCK_BULLET, "With people you choose: messages, files, voice notes, profile detail"
        "s, presence, friend requests, and call data are sent to the recipien"
        "ts or room participants you interact with. Information you post in a"
        " group room is available to other members of that room."},
    {LEGAL_BLOCK_BULLET, "Through the Tor network: Ember is designed to route connections over"
        " Tor. Tor relays can see limited network metadata (such as connectio"
        "n timing and volume) but cannot read end-to-end encrypted message co"
        "ntents. As with any network, your device, operating system, and the "
        "recipient’s device may reveal information outside Ember’s contro"
        "l."},
    {LEGAL_BLOCK_BULLET, "Reports and support by email or GitHub: If you choose Report on a me"
        "ssage or open Settings → Help & safety, Ember opens an in-app repo"
        "rt sheet where you can send report details by email to overflowtn@gm"
        "ail.com, open a GitHub issue form in your browser, or copy the repor"
        "t details. If you choose email, your email app and email provider tr"
        "ansmit the message to us; we use it only to review safety or support"
        " requests and respond, and retain it as long as needed to handle the"
        " request and meet legal obligations. If you choose GitHub, informati"
        "on you submit in a GitHub issue or form is sent to GitHub and is pub"
        "lic unless you choose otherwise. Do not include passwords, private k"
        "eys, sensitive personal information, private message contents, or il"
        "legal material unless necessary and safe; for child-safety reports, "
        "use email rather than public GitHub. GitHub’s own privacy policy g"
        "overns GitHub’s handling of that information."},
    {LEGAL_BLOCK_BULLET, "No sale, ads, or analytics: We do not sell personal information, run"
        " advertising, or use analytics/tracking SDKs."},
    {LEGAL_BLOCK_HEADING, "4. Storage, retention, and deletion"},
    {LEGAL_BLOCK_PARAGRAPH, "Your profile, conversations, attachments, and settings are stored lo"
        "cally on your device. On Android, local conversation data and privat"
        "e identity keys are stored in Ember’s app-private storage using an"
        " encrypted local database and platform-protected key storage where a"
        "vailable. Android cloud backup is disabled for Ember."},
    {LEGAL_BLOCK_PARAGRAPH, "You can delete your local data at any time from Settings → Delete "
        "everything, which removes your local profile, chats, keys, the local"
        " vault key and platform keystore alias, and cached capture/attachmen"
        "t files from the device, then starts a fresh profile. You can also c"
        "lear Ember’s storage or uninstall the app through Android settings"
        ". Because we do not hold your data on developer servers, we cannot d"
        "elete data from your device remotely, but deleting it locally remove"
        "s it from your device. Copies that other people have received, saved"
        ", or forwarded are outside our control."},
    {LEGAL_BLOCK_HEADING, "5. Security"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember uses encrypted peer-to-peer connections and stores local data "
        "in an encrypted vault. No security measure is perfect, and no app ca"
        "n protect data on a compromised device, against someone who has your"
        " unlocked device or passcode, or against a recipient who copies or s"
        "creenshots content. Keep your device and passcode secure and verify "
        "friend identities when security matters."},
    {LEGAL_BLOCK_HEADING, "6. Reports, abuse, and moderation"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is decentralized and does not host a central server of user co"
        "ntent. You can block another user locally from any message; blocked "
        "users’ messages and calls are hidden on your device, and they cann"
        "ot send you friend requests or direct messages. If you report conten"
        "t or a user, Ember opens an in-app report sheet with options to emai"
        "l overflowtn@gmail.com, open a GitHub issue form, or copy the report"
        " details. Reports are used to review compliance with our Community G"
        "uidelines & Terms and Child Safety Standards and to improve safety f"
        "eatures, and may be disclosed to law enforcement or service provider"
        "s when required by law or necessary to address serious harm, includi"
        "ng child sexual abuse and exploitation. We cannot remove content sto"
        "red on other people’s devices or independent copies of the softwar"
        "e, but we may remove content from official project spaces we control"
        ", restrict participation in those spaces, and cooperate with lawful "
        "requests."},
    {LEGAL_BLOCK_HEADING, "7. Children’s privacy"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is intended only for adults aged 18 and over and is not direct"
        "ed to children. We do not knowingly collect personal information fro"
        "m children through a developer-operated service. If you believe a ch"
        "ild is using Ember or has provided information, please contact us at"
        " overflowtn@gmail.com or use Settings → Help & safety. You can als"
        "o report child-safety concerns to local law enforcement or the appro"
        "priate child-protection authority."},
    {LEGAL_BLOCK_HEADING, "8. International users"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is peer-to-peer and does not maintain a developer server holdi"
        "ng your personal data. Connections travel through the Tor network, a"
        "nd report/support interactions may use email or GitHub, which operat"
        "e internationally. By using these features, you understand that info"
        "rmation you submit may be processed in other countries under the app"
        "licable provider’s terms and privacy policy."},
    {LEGAL_BLOCK_HEADING, "9. Your choices and rights"},
    {LEGAL_BLOCK_BULLET, "Choose what to include in your local profile during setup; to change"
        " profile details, use Settings → Delete everything and create a ne"
        "w profile."},
    {LEGAL_BLOCK_BULLET, "Manage microphone and biometric access in Android settings."},
    {LEGAL_BLOCK_BULLET, "Block or unblock people in the app under Settings → Blocked users."},
    {LEGAL_BLOCK_BULLET, "Delete local data with Settings → Delete everything, or uninstall "
        "the app / clear app storage."},
    {LEGAL_BLOCK_BULLET, "Contact us by email at overflowtn@gmail.com or via the issue tracker"
        " with privacy questions. Because we do not maintain accounts or a se"
        "rver database, we may not be able to identify data associated with y"
        "ou beyond what you voluntarily provide in your message."},
    {LEGAL_BLOCK_HEADING, "10. Changes to this policy"},
    {LEGAL_BLOCK_PARAGRAPH, "We may update this Privacy Policy to reflect changes to Ember or app"
        "licable requirements. We will update the “Last updated” date and"
        ", where appropriate, provide notice in the app or project repository"
        ". Continued use after an update means you accept the updated policy."},
    {LEGAL_BLOCK_HEADING, "11. Contact"},
    {LEGAL_BLOCK_PARAGRAPH, "For privacy questions, data-safety inquiries, child-safety concerns,"
        " or reports, email overflowtn@gmail.com or contact the Ember project"
        " through github.com/BinaryInkTN/Ember/issues. Our designated Child S"
        "afety and CSAM point of contact is the Ember project maintainer at B"
        "inaryInkTN, reachable at overflowtn@gmail.com."},
    {LEGAL_BLOCK_NOTE, "Ember is open source. You can inspect the source code at github.com/"
        "BinaryInkTN/Ember to verify how data is handled."},
};

static const LegalBlock LEGAL_TERMS_BLOCKS[] = {
    {LEGAL_BLOCK_META, "Effective date: December 29, 2026 · Last updated: December 29, 2026"},
    {LEGAL_BLOCK_CALLOUT, "The short version: Ember is an adults-only (18+) app for private con"
        "versations, communities, and calls among people who choose to connec"
        "t. Treat others with respect, follow the law, and never use Ember to"
        " harm, exploit, threaten, or deceive anyone. You can block people lo"
        "cally and report content or safety concerns from inside the app to t"
        "he project maintainers."},
    {LEGAL_BLOCK_PARAGRAPH, "These Community Guidelines & Terms of Use (“Terms”) govern your "
        "use of the Ember application for Android and related software, websi"
        "tes, and official project spaces (collectively, “Ember”), provid"
        "ed by the BinaryInkTN project. By installing or using Ember, you con"
        "firm that you are at least 18 years old and agree to these Terms and"
        " our Privacy Policy. If you do not agree or are under 18, do not use"
        " Ember."},
    {LEGAL_BLOCK_HEADING, "1. Eligibility and your responsibilities"},
    {LEGAL_BLOCK_BULLET, "You must be at least 18 years old (or the age of majority in your ju"
        "risdiction) to use Ember. Ember is not directed to or intended for c"
        "hildren. You confirm this when you accept these Terms in the app."},
    {LEGAL_BLOCK_BULLET, "You are responsible for your profile, messages, files, voice notes, "
        "calls, room names, and other content you create or share (“Your Co"
        "ntent”)."},
    {LEGAL_BLOCK_BULLET, "You are responsible for keeping your device, passcode, biometrics, a"
        "nd local data secure. Ember cannot recover messages or data that you"
        " delete or lose on your device."},
    {LEGAL_BLOCK_BULLET, "You must comply with all applicable laws and with the rules of any c"
        "ommunity or room you join."},
    {LEGAL_BLOCK_HEADING, "2. Community Guidelines — prohibited content and conduct"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember does not tolerate content or behavior that harms people or vio"
        "lates the law. The following are prohibited:"},
    {LEGAL_BLOCK_BULLET, "Child sexual abuse and exploitation (CSAE): Any sexual content invol"
        "ving minors, child sexual abuse material (CSAM), grooming, exploitat"
        "ion, sextortion, trafficking, or solicitation of minors is strictly "
        "prohibited. We report apparent CSAE to appropriate authorities as re"
        "quired by law."},
    {LEGAL_BLOCK_BULLET, "Sexually explicit content: Pornography and sexually explicit materia"
        "l are prohibited. Never share intimate images or recordings of anoth"
        "er person without their consent."},
    {LEGAL_BLOCK_BULLET, "Violence and threats: Threats of violence, incitement to violence, g"
        "lorification of mass violence or terrorism, and content that encoura"
        "ges self-harm or suicide."},
    {LEGAL_BLOCK_BULLET, "Harassment and hate: Bullying, stalking, intimidation, doxxing, targ"
        "eted abuse, or hateful attacks based on protected characteristics."},
    {LEGAL_BLOCK_BULLET, "Sexual exploitation and trafficking: Sexual exploitation, traffickin"
        "g, or facilitating either is prohibited."},
    {LEGAL_BLOCK_BULLET, "Privacy violations: Sharing another person’s private information, "
        "images, recordings, or messages without their consent."},
    {LEGAL_BLOCK_BULLET, "Illegal activity: Buying, selling, or promoting illegal drugs, weapo"
        "ns, stolen goods, fraudulent services, or other illegal goods or ser"
        "vices."},
    {LEGAL_BLOCK_BULLET, "Fraud, scams, and malicious software: Phishing, impersonation, decep"
        "tive schemes, malware, ransomware, or attempts to steal accounts or "
        "data."},
    {LEGAL_BLOCK_BULLET, "Spam and abuse: Unsolicited bulk messages, automated abuse, network "
        "attacks, attempts to bypass security measures, or disrupting other p"
        "eople’s use of the app."},
    {LEGAL_BLOCK_BULLET, "Impersonation: Pretending to be another person, organization, or pro"
        "ject maintainer in a way that misleads others."},
    {LEGAL_BLOCK_CALLOUT, "Zero tolerance for child sexual abuse and exploitation. Do not creat"
        "e, request, share, or promote child sexual abuse material or engage "
        "in any form of child exploitation. If you encounter it, report it to"
        " the project maintainers at overflowtn@gmail.com or through the in-a"
        "pp report sheet, and to local law enforcement or the appropriate chi"
        "ld-protection authority (for example, the National Center for Missin"
        "g & Exploited Children in the United States). Do not forward or atta"
        "ch CSAM."},
    {LEGAL_BLOCK_HEADING, "3. Respectful use and consent"},
    {LEGAL_BLOCK_PARAGRAPH, "Record voice notes or calls only with appropriate consent, and do no"
        "t record or share other people’s conversations without permission."
        " Be careful with personal information you share in group rooms; room"
        "s may include people you do not know well. Use Ember’s block and r"
        "eport tools if someone makes you feel unsafe."},
    {LEGAL_BLOCK_HEADING, "4. Reporting content and blocking users"},
    {LEGAL_BLOCK_SUBHEADING, "Blocking"},
    {LEGAL_BLOCK_PARAGRAPH, "On any message you received, open the message actions menu and choos"
        "e Block user. Blocked users are hidden from your chats and messages;"
        " their calls, direct messages, and friend requests are ignored on yo"
        "ur device. You can review and unblock people in Settings → Blocked"
        " users."},
    {LEGAL_BLOCK_SUBHEADING, "Reporting"},
    {LEGAL_BLOCK_PARAGRAPH, "Open the message actions menu and choose Report. Ember opens an in-a"
        "pp Report content sheet where you can describe the concern and choos"
        "e Send report by email (to overflowtn@gmail.com), Open GitHub report"
        " form, or Copy report details. You can also open Settings → Help &"
        " safety for general safety concerns, bugs, or support; it offers the"
        " same options and a link to these Child Safety Standards."},
    {LEGAL_BLOCK_PARAGRAPH, "Include enough information for us to understand the report, but do n"
        "ot include passwords, private keys, or sensitive personal informatio"
        "n unless needed. For child-safety, CSAM, or other sensitive reports,"
        " use email so the report is not public; do not post CSAM or intimate"
        " images on GitHub. Reports submitted through GitHub are subject to G"
        "itHub’s terms and privacy policy."},
    {LEGAL_BLOCK_SUBHEADING, "What we do with reports"},
    {LEGAL_BLOCK_PARAGRAPH, "We review reports to assess violations of these Guidelines and appli"
        "cable law. Where we control an official project space or distributio"
        "n channel, we may remove content, restrict participation, or remove "
        "apps/builds from that channel. Because Ember is peer-to-peer and doe"
        "s not host user messages on developer servers, we cannot delete cont"
        "ent stored on other users’ devices or in independent copies of the"
        " software. We may update Ember’s safety features, block abusive in"
        "frastructure, preserve information as required, and cooperate with l"
        "awful requests or reports to authorities. We are not obligated to ac"
        "t on anonymous or incomplete reports, and we may preserve or disclos"
        "e information only as permitted by law."},
    {LEGAL_BLOCK_HEADING, "5. Child Safety Standards"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is provided by the BinaryInkTN project. We are committed to ke"
        "eping Ember free of child sexual abuse and exploitation (CSAE) and c"
        "hild sexual abuse material (CSAM). These Child Safety Standards appl"
        "y to all use of Ember and all content and conduct connected with the"
        " app."},
    {LEGAL_BLOCK_SUBHEADING, "Published standards and prohibited conduct"},
    {LEGAL_BLOCK_PARAGRAPH, "Our Community Guidelines prohibit CSAE and CSAM in all forms, includ"
        "ing grooming, sextortion, sexual solicitation of minors, trafficking"
        ", and creating, requesting, sharing, or promoting sexual content inv"
        "olving minors. We have zero tolerance for this conduct and may remov"
        "e access to official project spaces, distribution channels, or build"
        "s when we become aware of violations."},
    {LEGAL_BLOCK_SUBHEADING, "In-app reporting and feedback"},
    {LEGAL_BLOCK_PARAGRAPH, "You can contact us from inside Ember without needing to find an exte"
        "rnal website: open the actions menu on a received message and choose"
        " Report, or open Settings → Help & safety. This opens our in-app s"
        "afety report sheet with options to send a private report by email to"
        " overflowtn@gmail.com, open the GitHub report form, or copy the repo"
        "rt details. You can also open these Child Safety Standards from that"
        " sheet. For a safety issue involving a child, use email so the repor"
        "t is not public, and do not forward or attach CSAM. If someone is in"
        " immediate danger, contact local emergency services or law enforceme"
        "nt first."},
    {LEGAL_BLOCK_SUBHEADING, "Addressing CSAM and CSAE reports"},
    {LEGAL_BLOCK_PARAGRAPH, "We review child-safety reports and take appropriate action in accord"
        "ance with these standards and applicable law. When we obtain actual "
        "knowledge of CSAM within spaces we control, we will remove it, restr"
        "ict access, and report it to the National Center for Missing & Explo"
        "ited Children (NCMEC) or the appropriate regional child-safety autho"
        "rity and/or law enforcement as required by law. Because Ember is pee"
        "r-to-peer and does not host user messages on developer servers, we c"
        "annot delete content stored on other devices, but we will cooperate "
        "with lawful requests, preserve information as required, and improve "
        "safety controls to address abuse."},
    {LEGAL_BLOCK_SUBHEADING, "Legal compliance and point of contact"},
    {LEGAL_BLOCK_PARAGRAPH, "We comply with applicable child-safety and CSAM laws, including repo"
        "rting and recordkeeping requirements where they apply. Our designate"
        "d Child Safety and CSAM point of contact is the Ember project mainta"
        "iner at BinaryInkTN, available at overflowtn@gmail.com."},
    {LEGAL_BLOCK_CALLOUT, "These standards are published at binaryinktn.github.io/Ember/terms.h"
        "tml#child-safety so they are globally accessible to users, parents, "
        "and authorities."},
    {LEGAL_BLOCK_HEADING, "6. Your Content and intellectual property"},
    {LEGAL_BLOCK_PARAGRAPH, "You keep ownership of Your Content. You grant other participants onl"
        "y the permissions needed to receive and display what you send them t"
        "hrough Ember. You represent that you have the rights needed to share"
        " Your Content and that it does not infringe anyone’s rights."},
    {LEGAL_BLOCK_PARAGRAPH, "Ember’s source code is made available under the MIT License. Third"
        "-party libraries remain under their respective licenses. These Terms"
        " do not grant you any right to use Ember’s name, logos, or tradema"
        "rks in a misleading way, or to imply endorsement by the project."},
    {LEGAL_BLOCK_PARAGRAPH, "If you believe content in an official project space infringes your c"
        "opyright or other rights, contact us at overflowtn@gmail.com with de"
        "tails so we can review a takedown or correction request."},
    {LEGAL_BLOCK_HEADING, "7. Open-source software and decentralized operation"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is open-source software. Anyone can inspect, modify, or distri"
        "bute it under its license. The developer does not control independen"
        "t copies, forks, self-hosted communities, or third-party builds. The"
        "se Terms apply to your use of the official Ember app and official pr"
        "oject spaces; they do not make us responsible for content or conduct"
        " in spaces we do not operate."},
    {LEGAL_BLOCK_HEADING, "8. No warranty and limitation of liability"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is provided on an “as is” and “as available” basis, wi"
        "thout warranties of any kind, express or implied, to the fullest ext"
        "ent permitted by law. We do not warrant that the app will be uninter"
        "rupted, error-free, secure, or that messages will be delivered or st"
        "ored reliably. To the fullest extent permitted by law, the project m"
        "aintainers and contributors will not be liable for indirect, inciden"
        "tal, special, consequential, or punitive damages, loss of data, loss"
        " of profits, or harm arising from your use of Ember or from other us"
        "ers’ conduct. Nothing in these Terms limits liability that cannot "
        "be limited by applicable law."},
    {LEGAL_BLOCK_HEADING, "9. Suspension and termination"},
    {LEGAL_BLOCK_PARAGRAPH, "You may stop using Ember at any time by uninstalling it and deleting"
        " your local data. We may remove access to official project spaces or"
        " distribution channels, or stop supporting a build, if we reasonably"
        " believe these Terms are being violated or if required by law. Becau"
        "se Ember is decentralized, we cannot remotely disable the app on you"
        "r device or erase data stored on other devices."},
    {LEGAL_BLOCK_HEADING, "10. Changes to these Terms"},
    {LEGAL_BLOCK_PARAGRAPH, "We may update these Terms from time to time. The updated version wil"
        "l be posted on this page with a new “Last updated” date. If chan"
        "ges are material, we may provide additional notice in the app or rep"
        "ository. Continued use after the update means you accept the revised"
        " Terms."},
    {LEGAL_BLOCK_HEADING, "11. Contact"},
    {LEGAL_BLOCK_PARAGRAPH, "Questions, reports, child-safety concerns, and legal notices can be "
        "sent by email to overflowtn@gmail.com or through github.com/BinaryIn"
        "kTN/Ember/issues. Our designated Child Safety and CSAM point of cont"
        "act is the Ember project maintainer at BinaryInkTN, reachable at ove"
        "rflowtn@gmail.com."},
};

static const LegalBlock LEGAL_CHILD_SAFETY_BLOCKS[] = {
    {LEGAL_BLOCK_META, "Effective date: December 29, 2026 · Part of Ember's Community Guide"
        "lines & Terms"},
    {LEGAL_BLOCK_HEADING, "Child Safety Standards"},
    {LEGAL_BLOCK_PARAGRAPH, "Ember is provided by the BinaryInkTN project. We are committed to ke"
        "eping Ember free of child sexual abuse and exploitation (CSAE) and c"
        "hild sexual abuse material (CSAM). These Child Safety Standards appl"
        "y to all use of Ember and all content and conduct connected with the"
        " app."},
    {LEGAL_BLOCK_SUBHEADING, "Published standards and prohibited conduct"},
    {LEGAL_BLOCK_PARAGRAPH, "Our Community Guidelines prohibit CSAE and CSAM in all forms, includ"
        "ing grooming, sextortion, sexual solicitation of minors, trafficking"
        ", and creating, requesting, sharing, or promoting sexual content inv"
        "olving minors. We have zero tolerance for this conduct and may remov"
        "e access to official project spaces, distribution channels, or build"
        "s when we become aware of violations."},
    {LEGAL_BLOCK_SUBHEADING, "In-app reporting and feedback"},
    {LEGAL_BLOCK_PARAGRAPH, "You can contact us from inside Ember without needing to find an exte"
        "rnal website: open the actions menu on a received message and choose"
        " Report, or open Settings → Help & safety. This opens our in-app s"
        "afety report sheet with options to send a private report by email to"
        " overflowtn@gmail.com, open the GitHub report form, or copy the repo"
        "rt details. You can also open these Child Safety Standards from that"
        " sheet. For a safety issue involving a child, use email so the repor"
        "t is not public, and do not forward or attach CSAM. If someone is in"
        " immediate danger, contact local emergency services or law enforceme"
        "nt first."},
    {LEGAL_BLOCK_SUBHEADING, "Addressing CSAM and CSAE reports"},
    {LEGAL_BLOCK_PARAGRAPH, "We review child-safety reports and take appropriate action in accord"
        "ance with these standards and applicable law. When we obtain actual "
        "knowledge of CSAM within spaces we control, we will remove it, restr"
        "ict access, and report it to the National Center for Missing & Explo"
        "ited Children (NCMEC) or the appropriate regional child-safety autho"
        "rity and/or law enforcement as required by law. Because Ember is pee"
        "r-to-peer and does not host user messages on developer servers, we c"
        "annot delete content stored on other devices, but we will cooperate "
        "with lawful requests, preserve information as required, and improve "
        "safety controls to address abuse."},
    {LEGAL_BLOCK_SUBHEADING, "Legal compliance and point of contact"},
    {LEGAL_BLOCK_PARAGRAPH, "We comply with applicable child-safety and CSAM laws, including repo"
        "rting and recordkeeping requirements where they apply. Our designate"
        "d Child Safety and CSAM point of contact is the Ember project mainta"
        "iner at BinaryInkTN, available at overflowtn@gmail.com."},
    {LEGAL_BLOCK_CALLOUT, "These standards are published at binaryinktn.github.io/Ember/terms.h"
        "tml#child-safety so they are globally accessible to users, parents, "
        "and authorities."},
};

const LegalDocument LEGAL_DOCUMENTS[LEGAL_DOC_COUNT] = {
    [LEGAL_DOC_TERMS] = {
        "Community guidelines & Terms",
        "Effective December 29, 2026 · Rules, reporting, and Child Safety Standards.",
        LEGAL_TERMS_BLOCKS,
        sizeof(LEGAL_TERMS_BLOCKS) / sizeof(LEGAL_TERMS_BLOCKS[0]),
    },
    [LEGAL_DOC_PRIVACY] = {
        "Privacy Policy",
        "Effective December 29, 2026 · How Ember handles your data on your device.",
        LEGAL_PRIVACY_BLOCKS,
        sizeof(LEGAL_PRIVACY_BLOCKS) / sizeof(LEGAL_PRIVACY_BLOCKS[0]),
    },
    [LEGAL_DOC_CHILD_SAFETY] = {
        "Child Safety Standards",
        "Effective December 29, 2026 · Published standards, in-app reporting, and CSAM response.",
        LEGAL_CHILD_SAFETY_BLOCKS,
        sizeof(LEGAL_CHILD_SAFETY_BLOCKS) / sizeof(LEGAL_CHILD_SAFETY_BLOCKS[0]),
    },
};

const LegalDocument *legal_document_get(LegalDocumentId id)
{
    if (id < 0 || id >= LEGAL_DOC_COUNT)
        return NULL;
    return &LEGAL_DOCUMENTS[id];
}
